#include "Desk.hpp"

namespace ribbon {
class SignalLine final : public QWidget {
    QColor color;
    bool running=false;
    int strength=0;
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setOpacity(running ? .42+.058*strength : .75);
        painter.fillRect(rect(),color);
    }
public:
    void sync(const Object& route) {
        const bool live=route["state"]=="running";
        const auto next=flag(route,"enabled") ? tone(route) : QColor("#777268");
        if (color!=next || live!=running) {color=next; running=live; update();}
    }
    void setStrength(int n) {
        if (running && strength!=n) {strength=n; update();}
    }
};

RouteCard::RouteCard(Desk& host,QString key) : desk(host),id(key) {
    setObjectName("strip");
    setFocusPolicy(Qt::StrongFocus);
    auto rows = stack(this,13,10);
    auto top = row(nullptr,0,9);
    rows->addLayout(top);
    auto device = panel("tile");
    device->setMinimumWidth(178);
    auto info = row(device,7);
    icon = label("◉","aqua");
    icon->setFixedWidth(22);
    info->addWidget(icon);
    auto group = stack(nullptr,0,1);
    info->addLayout(group,1);
    group->addWidget(name = label("","strong"));
    group->addWidget(kind = label("","metric"));
    for (auto l : {name,kind}) l->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    top->addWidget(device,4);
    auto pipe = row(nullptr,0,0);
    top->addLayout(pipe,6);
    pipe->addWidget(line = new SignalLine,1);
    line->setFixedHeight(3);
    pipe->addWidget(status = label(""),0,Qt::AlignVCenter);
    auto tail = label("");
    tail->setFixedHeight(3);
    tail->setStyleSheet("background:#465b58");
    pipe->addWidget(tail,1);
    out = picker("Route destination",[this](QString dest) {
        auto o = lookup(desk.state["outputs"].toArray(),dest);
        if (!o.isEmpty()) desk.patch(id,{{"destEndpointId",dest},{"destName",o["name"]}});
    });
    top->addWidget(out,5);
    top->addWidget(pause = button("Ⅱ","Pause or resume route",[this] {
        auto r = lookup(desk.state["routes"].toArray(),id);
        desk.patch(id,{{"enabled",!flag(r,"enabled")}});
    }));
    top->addWidget(button("×","Remove route",[this]{ desk.remove(id); }));
    auto well = panel("well");
    auto meters = row(well,10,14);
    auto clear = [this]{ desk.send("clearClips"); };
    meters->addWidget(in = new Meter(Meter::Input,clear),1);
    meters->addWidget(post = new Meter(Meter::Output,clear),1);
    rows->addWidget(well);
    rows->addWidget(mix = new Mix(desk,false));
    rows->addWidget(alerts = new QWidget);
    stack(alerts);
    alerts->hide();
}

void RouteCard::mousePressEvent(QMouseEvent* e) {
    if (e->button()==Qt::LeftButton) desk.select(id);
}
void RouteCard::levels(const Array& samples) {
    in->updateFrame(samples);
    post->updateFrame(samples);
    const int strength = qRound(std::clamp(std::max(samples.at(4).toDouble(),samples.at(5).toDouble())*3.5,0.,1.)*10);
    line->setStrength(strength);
}

void RouteCard::sync(const Object& r) {
    highlight(this,desk.selected==id);
    auto title = str(r,"sourceName");
    setAccessibleName(title+" to "+str(r,"destName"));
    name->setToolTip(title);
    name->setText(name->fontMetrics().elidedText(title,Qt::ElideRight,std::max(110,(desk.width()-460)*4/15-47)));
    const bool capture = r["sourceKind"]=="capture";
    line->sync(r);
    auto mode=str(r,"inputMode");
    auto channel=mode=="mono_l" || mode=="mono_r"
        ? QString::number(1+num(r,mode=="mono_l" ? "srcChL" : "srcChR"))+" MONO"
        : pairName(num(r,"srcChL"),num(r,"srcChR"));
    kind->setText(capture ? "INPUT \u00b7 CH "+channel :
        r["sourceKind"]=="app" ? "APP LOOPBACK" : "SYSTEM LOOPBACK");
    icon->setText(capture ? "◉" : "◎");
    for (QJsonValue a : desk.state["apps"].toArray()) {
        if (r["sourceKind"]=="app" && (a["pid"] == r["sourcePid"] ||
            (!str(r,"sourceIdentityKey").isEmpty() && a["identityKey"]==r["sourceIdentityKey"]))) {
            auto image = desk.appIcon(a["exePath"].toString());
            if (!image.isNull()) icon->setPixmap(image.pixmap(20,20));
            break;
        }
    }
    status->setText(statusText(r));
    status->setToolTip(str(r,"reason"));
    QString css = QString("color:%1;background:#11100f;font-size:10px;font-weight:bold;"
        "padding:3px 8px;border:1px solid %1;border-radius:10px").arg(tone(r).name());
    if (status->styleSheet()!=css) status->setStyleSheet(css);
    const auto outputs = desk.state["outputs"].toArray();
    auto dest = str(r,"destEndpointId");
    const auto ep = lookup(outputs,dest);
    Options opts;
    if (ep.isEmpty()) opts.append({dest,str(r,"destName")+" (offline)"});
    for (QJsonValue o : outputs) opts.append({o["id"].toString(),o["name"].toString()+endpointBadge(o.toObject(),true)});
    fill(out,opts,dest);
    pause->setText(flag(r,"enabled") ? "Ⅱ" : "▶");
    highlight(pause,flag(r,"enabled"));
    in->title("INPUT (PRE-FADER)");
    post->title("SEND (POST-FADER · CH "+pairName(num(r,"destChL"),num(r,"destChR"))+")",flag(r,"clipped"));
    mix->sync(r);

    // Rebuild notices only when their actions or explanatory text change.
    Object next;
    for (auto field : {"originalMuted","autoMutedForSafety","muted","doubleMonitoring","feedbackBlocked",
                       "originalEndpointName","reason","state","sourceKind"})
        next[field] = r[field];
    next["channels"] = ep["channels"];
    if (next == previous) return;
    previous = next;
    auto layout = alerts->layout();
    while (auto item = layout->takeAt(0)) {
        item->widget()->hide();
        item->widget()->deleteLater();
        delete item;
    }
    auto notice = [&](QString text,QString action = {},Action fn = {}) {
        auto container = panel("tile");
        auto bar = row(container,8);
        auto msg = label(text,"alert");
        msg->setWordWrap(true);
        bar->addWidget(msg,1);
        if (fn) bar->addWidget(button(action,action,fn));
        layout->addWidget(container);
    };
    if (flag(r,"autoMutedForSafety") && flag(r,"muted") && !flag(r,"feedbackBlocked"))
        notice("Started muted to prevent feedback. Check input levels before unmuting.","Unmute Now",
            [this]{ desk.patch(id,{{"muted",false}}); });
#ifdef Q_OS_WIN
    if (r["sourceKind"]=="app" && flag(r,"originalMuted"))
        notice("Windows has muted this app.","Unmute in Windows",[this]{ desk.send("unmuteAppInWindows",{{"id",id}}); });
#endif
    if (flag(r,"doubleMonitoring") && !flag(r,"originalMuted")) {
        auto text = "Already playing on "+str(r,"originalEndpointName")+". Choose a different output to avoid hearing it twice.";
#ifdef Q_OS_WIN
        notice(text,"Windows App Volume",[this]{ desk.send("openAppVolumeSettings"); });
#else
        notice(text);
#endif
    }
    auto s = str(r,"state");
    if (s=="channel_unavailable") {
        int right = num(ep,"channels")==1 ? 0 : 1;
        notice(str(r,"reason"),"Remap to Ch "+pairName(0,right),
            [this,right]{ desk.patch(id,{{"destChL",0},{"destChR",right}}); });
    } else if (s=="error" || s.startsWith("waiting") || s=="retrying" || flag(r,"feedbackBlocked") ||
        (s=="no_signal" && !str(r,"reason").isEmpty())) notice(str(r,"reason"));
    alerts->setVisible(layout->count()>0);
}

void Desk::add(Object src,Object dest,int left,int right) {
    if (dest.isEmpty()) dest = target(src);
    if (src.isEmpty() || dest.isEmpty() || flag(src,"offline") || flag(dest,"offline")) return;
    Object args{{"destEndpointId",dest["id"]},{"destName",dest["name"]},{"destChL",left},
                {"destChR",right<0 ? (num(dest,"channels")==1 ? 0 : 1) : right}};
    for (auto k : {"sourceKind","sourceName","sourcePid","sourceExe","sourceEndpointId","sourceIdentityKey"})
        if (src.contains(k)) args[k] = src[k];
    send("addRoute",args);
}

Object Desk::target(Object src) const {
    return destination(state["outputs"].toArray(),choice,str(src,"endpointId"));
}

void Desk::quickOptions() {
    auto inputs = sources(state,false);
    Options src{{"","Choose a source"}},dst;
    Object picked,playing;
    for (auto& s : inputs) {
        auto id = sourceKey(s);
        if (id==sourceId) picked=s;
        if (playing.isEmpty() && flag(s,"active")) playing=s;
        QString hint=s["sourceKind"]=="system" ? " (starts muted)" :
            s["sourceKind"]=="capture" ? QString(" (%1ch, starts muted)").arg(num(s,"channels")) :
            flag(s,"active") ? " (Playing)" : " (Idle)";
        src.append({id,str(s,"sourceName")+hint});
    }
    if (picked.isEmpty()) {
        picked=playing;
        sourceId=picked.isEmpty() ? QString() : sourceKey(picked);
    }
    fill(source,src,sourceId);
    auto dest = target(picked);
    if (dest.isEmpty()) dst.push_back({"",choice.isEmpty() ? "No outputs available" : "Saved output offline"});
    for (QJsonValue o : state["outputs"].toArray()) {
        dst.append({o["id"].toString(),QString("%1 (%2ch)%3").arg(o["name"].toString()).arg(o["channels"].toInt())
            .arg(endpointBadge(o.toObject(),false)) +
            (picked["endpointId"]==o["id"] ? " - already playing here" : "")});
    }
    fill(output,dst,str(dest,"id"));
    create->setEnabled(!picked.isEmpty() && !dest.isEmpty());
    presets[0]->setEnabled(!playing.isEmpty() && !target(playing).isEmpty());
    presets[1]->setEnabled(!state["inputs"].toArray().isEmpty() && !dest.isEmpty());
    presets[2]->setEnabled(!dest.isEmpty());
    auto alternate=target(playing);
#ifdef Q_OS_WIN
    for (QJsonValue o:state["outputs"].toArray())
        if (o["id"]!=playing["endpointId"]) {alternate=o.toObject();break;}
#endif
    Object mic;
    for (const auto& s : inputs) if (s["sourceKind"]=="capture" && (mic.isEmpty() || flag(s,"isDefault"))) mic=s;
    const auto virtCable = preferredVirtualCable(state["outputs"].toArray());
    const Object discordSrc = !playing.isEmpty() ? playing : mic;
    presets[3]->setEnabled(virtCable.isEmpty() || !discordSrc.isEmpty());
    const int cardTextW = std::max(145,(width()-(width()<1050 ? 213 : 276)-140)/2);
    auto card=[&](int index,QString from,Object to) {
        auto b=presets[index];
        auto title=b->accessibleName();
        auto detail=from.isEmpty() ? (index==0 ? QString("Play audio in an app") : QString("Connect a microphone")) :
            to.isEmpty() ? QString("Choose an available output") : from+"\n\u2192 "+str(to,"name");
        b->setToolTip(title+"\n"+detail);
        auto lines=detail.split('\n');
        for (auto& text : lines) text=b->fontMetrics().elidedText(text,Qt::ElideRight,cardTextW).replace("&","&&");
        const QString heading = b->property("cardTitle").toString();
        b->setText(heading+"\n\n"+lines.join('\n')+(index && b->isEnabled() ? "\nStarts muted" : ""));
    };
    card(0,str(playing,"sourceName"),alternate);
    card(1,str(mic,"sourceName"),dest);
    card(2,"System audio",dest);
    {
        auto b=presets[3];
        const QString heading = b->property("cardTitle").toString();
        QString detail;
        if (virtCable.isEmpty()) {
            detail="Install optional Patch Ribbon Cable add-on \u2192";
        } else {
            const auto cableName = str(virtCable,"name");
            detail = discordSrc.isEmpty()
                ? QString("Play audio or connect a mic\nSet Discord/OBS mic to %1").arg(cableName)
                : QString("%1 \u2192 %2\nSet Discord/OBS mic to %2").arg(str(discordSrc,"sourceName"),cableName);
        }
        b->setToolTip(heading+"\n"+detail);
        auto lines=detail.split('\n');
        for (auto& text : lines) text=b->fontMetrics().elidedText(text,Qt::ElideRight,cardTextW).replace("&","&&");
        b->setText(heading+"\n\n"+lines.join('\n'));
    }
}

void Desk::recipe(int index) {
    auto all = sources(state,false);
    auto endpoints = state["outputs"].toArray();
    if (!index) {
        for (auto src : all) if (flag(src,"active")) {
            auto dest = target(src);
#ifdef Q_OS_WIN
            for (QJsonValue o : endpoints) if (o["id"]!=src["endpointId"]) { dest = o.toObject(); break; }
#endif
            if (dest.isEmpty()) return;
            choice = str(dest,"id");
            add(src,dest);
            return;
        }
        return;
    }
    if (index==3) {
        auto virt = preferredVirtualCable(endpoints);
        if (virt.isEmpty()) {
            cables();
            return;
        }
        Object src;
        for (const auto& s : all) if (flag(s,"active")) { src = s; break; }
        if (src.isEmpty()) {
            for (const auto& s : all) if (s["sourceKind"]=="capture" && (src.isEmpty() || flag(s,"isDefault"))) src = s;
        }
        if (src.isEmpty()) return;
        choice = str(virt,"id");
        add(src,virt);
        return;
    }
    if (index==1 || index==2) {
        if (all.isEmpty()) return;
        Object src = all.first();
        if (index==1) {
            src={};
            for (auto input : all) if (input["sourceKind"]=="capture") {
                if (src.isEmpty() || flag(input,"isDefault")) src=input;
            }
        }
        add(src,lookup(endpoints,output->currentData().toString()));
        return;
    }
    for (const auto& item : all) if (sourceKey(item)==sourceId) {
        add(item,lookup(endpoints,output->currentData().toString()));
        return;
    }
}

void Desk::setupSimple() {
    auto scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    auto body = new QWidget;
    scroll->setWidget(body);
    pages->addWidget(scroll);
    cards = stack(body,16,12);
    quick = panel("panel");
    auto bar = row(quick,11,9);
    bar->addWidget(label("PATCH","aqua"));
    source = picker("Source",[this](QString key){ sourceId=key; quickOptions(); });
    output = picker("Output",[this](QString key){ choice=key; quickOptions(); rail->sync(true); });
    bar->addWidget(source,1);
    bar->addWidget(label("→","aqua"));
    bar->addWidget(output,1);
    bar->addWidget(create=button("＋  Create Route","Create route",[this]{ recipe(4); },"primary"));
    bar->addWidget(clear=button("Clear All","Clear all routes",[this]{ clearRoutes(); }));
    cards->addWidget(quick);
    buses = new QWidget;
    auto busLayout = new QGridLayout(buses);
    busLayout->setContentsMargins(0,0,0,0);
    cards->addWidget(buses);
    recipes = panel("panel");
    auto stage = stack(recipes,22,14);
    auto header = row(nullptr);
    auto intro = stack(nullptr);
    intro->addWidget(label("Start with a Patch Recipe","heading"));
    auto hint = label("Choose a starting patch, use + next to a source, or switch to Matrix for channel routing.","hint");
    hint->setWordWrap(true);
    intro->addWidget(hint);
    header->addLayout(intro,1);
    auto art = label("");
    art->setPixmap(QIcon(":/recipe.svg").pixmap(176,100));
    header->addWidget(art);
    stage->addLayout(header);
    auto list = new QGridLayout;
    list->setContentsMargins(0,0,0,0);
    list->setSpacing(10);
    list->setColumnStretch(0,1);
    list->setColumnStretch(1,1);
    stage->addLayout(list);
    struct RecipeDef { QString title; QString accessible; };
    const QList<RecipeDef> defs{
        {"Route Active App","Route Active App"},
        {"Monitor Mic Safely","Monitor Mic Safely"},
        {"Capture System Audio","Capture System Audio"},
        {"Route to Discord / OBS","Route to Discord or OBS"}
    };
    for (const auto& def : defs) {
        int index = presets.size();
        auto b = button(def.title,def.accessible,[this,index]{ recipe(index); },"recipe");
        b->setProperty("cardTitle",def.title);
        b->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        b->setMinimumHeight(92);
        list->addWidget(b,index/2,index%2);
        presets.append(b);
    }
    cards->addWidget(recipes);
    cards->addStretch();
}
} // namespace ribbon
