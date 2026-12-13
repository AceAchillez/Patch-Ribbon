#include "Desk.hpp"
#include <cmath>

namespace ribbon {
Meter::Meter(int type,Action clearClips) : stage(type), clear(std::move(clearClips)) {
    setFixedHeight(stage == Bus ? 37 : 54);
    setMinimumWidth(100);
    clock.start();
}
void Meter::title(QString text,bool clipped) {
    if (caption == text && clip == clipped) return;
    caption = text;
    clip = clipped;
    setAccessibleName(caption);
    setToolTip(clip ? "Clipped · Click to clear all clips" : caption);
    setCursor(clip ? Qt::PointingHandCursor : Qt::ArrowCursor);
    update();
}
void Meter::mousePressEvent(QMouseEvent* event) {
    if (clip && event->button() == Qt::LeftButton) clear();
    else event->ignore();
}

static double norm(double db) {
    db = std::clamp(db,-60.,0.);
    return db <= -20 ? (db + 60)*.35/40 : .35 + (db+20)*.65/20;
}

void Meter::updateFrame(const Array& samples) {
    const double now = clock.elapsed();
    const double dt = std::clamp((now-last)/1000.,.001,.1);
    last = now;
    auto db = [&](int index,int fallback) {
        return 20*std::log10(std::max(.001,samples.at(index).toDouble(samples.at(fallback).toDouble())));
    };
    bool changed = false;
    for (int i=0; i<2; ++i) {
        auto& c = channels[i];
        const auto before = c;
        const int pin = stage == Output ? i+2 : i;
        const auto peak = db(pin,pin);
        const auto rms = db((stage == Input ? 7 : stage == Output ? 4 : 2) + i,pin);
        c.peak = peak > c.peak ? peak : std::max(-60.,c.peak-24*dt);
        c.rms = rms > c.rms ? rms : std::max(-60.,c.rms-20.4*dt);
        if (peak >= c.hold) {
            c.hold = peak;
            c.until = now + 1400;
        } else if (now > c.until) c.hold = std::max(c.peak,c.hold-18*dt);
        changed |= before.peak != c.peak || before.rms != c.rms || before.hold != c.hold;
    }
    if (changed) update();
}

void Meter::paintEvent(QPaintEvent*) {
    QPainter p(this);
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setPixelSize(11);
    p.setFont(f);
    const double held = std::max(channels[0].hold,channels[1].hold);
    const QString readout = (clip ? "CLIP  " : "") +
        (held <= -59.5 ? QString("−∞") : QString::number(held,'f',1)) + " dBFS";
    int reserve = p.fontMetrics().horizontalAdvance(readout)+12;
    p.setPen(QColor("#bab5ab"));
    p.drawText(0,12,p.fontMetrics().elidedText(caption,Qt::ElideRight,width()-reserve));
    p.setPen(QColor(clip ? "#ff5a4e" : "#85ced1"));
    f.setBold(true);
    p.setFont(f);
    p.drawText(rect().adjusted(0,0,-1,0),Qt::AlignRight|Qt::AlignTop,readout);
    f.setPixelSize(9);
    p.setFont(f);
    const int w = width()-14;
    const int count = std::clamp((w+2)/6,18,40);
    const double pitch = (w+2.)/count;
    for (int i=0; i<2; ++i) {
        auto& c = channels[i];
        auto tip = [&](double d) { return d <= -59 ? -1 : std::min(count-1,int(norm(d)*count)); };
        const int y = 19+i*(stage == Bus ? 8 : 10);
        p.setPen(QColor("#989389"));
        p.drawText(0,y+7,i ? "R" : "L");
        for (int j=0; j<count; ++j) {
            const bool peak = j == tip(c.peak) || j == tip(c.hold);
            const double fraction = (j+1.)/count;
            QColor col(fraction > norm(-3) ? "#ff5a4e" : fraction > norm(-12) ?
                "#f5c259" : peak ? "#b3f1f4" : "#85ced1");
            if (!peak && j >= qRound(norm(c.rms)*count)) col.setAlpha(31);
            p.fillRect(QRectF(14+j*pitch,y,std::max(1.,pitch-2),stage == Bus ? 6 : 7),col);
        }
    }
    if (stage != Bus && w > 160) {
        p.setPen(QColor("#989389"));
        for (int db : {-48,-20,-12,-6,0})
            p.drawText(14+qRound(w*norm(db))-9,49,QString::number(db));
    }
}

class Fader final : public QSlider {
public:
    std::function<void(double)> adjust;
    Fader() : QSlider(Qt::Horizontal) {}
    void mouseDoubleClickEvent(QMouseEvent*) override { adjust(0); }
    void wheelEvent(QWheelEvent* e) override {
        if (e->angleDelta().y()) {
#ifdef Q_OS_MACOS
            constexpr auto fine = Qt::MetaModifier;
#else
            constexpr auto fine = Qt::ControlModifier;
#endif
            double amount = e->modifiers().testFlag(fine) ? .1 : .5;
            adjust(std::clamp(property("db").toDouble() + (e->angleDelta().y()>0 ? amount : -amount),-60.,12.));
        }
        e->accept();
    }
};

static QString gainText(double db) {
    if (db<=-60.) return QStringLiteral("\u2212\u221e dB");
    return (db>0 ? "+" : "") + QString::number(db,'f',1)+" dB";
}

void Mix::commitGain() {
    gainTimer.stop();
    desk.patch(id,{{"gainDb",pendingGain}});
}

Mix::Mix(Desk& host,bool inspect) : desk(host), inspector(inspect) {
    auto rows = stack(this);
    auto top = row(nullptr);
    rows->addLayout(top);
    auto f = new Fader;
    slider = f;
    slider->setAccessibleName("Route gain in dB");
    slider->setRange(0,inspector ? 144 : 400);
    slider->setMinimumHeight(25);
    slider->setMinimumWidth(60);
    gainTimer.setSingleShot(true);
    gainTimer.setTimerType(Qt::PreciseTimer);
    connect(&gainTimer,&QTimer::timeout,this,&Mix::commitGain);
    connect(slider,&QSlider::sliderReleased,this,[this]{if (gainTimer.isActive()) commitGain();});
    f->adjust = [this](double db) {
        slider->setProperty("db",db);
        gain->setText(gainText(db));
        pendingGain=db;
        if (!slider->isSliderDown()) commitGain();
        else if (!gainTimer.isActive()) gainTimer.start(16);
    };
    connect(slider,&QSlider::valueChanged,this,[this,f](int n) {
        const double p = n/4.;
        const double db = p<=75 ? -60+std::pow(p/75,1/1.55)*60 : (p-75)*12/25;
        f->adjust(inspector ? n/2.-60 : std::round(db*2)/2);
    });
    top->addWidget(slider,1);
    gain = button("0.0 dB","Reset gain to unity",[f] { f->adjust(0); },"compact");
    gain->setFixedWidth(75);
    top->addWidget(gain);
    auto pair = [this](bool input) {
        return picker(input ? "Source channel pair" : "Destination channel pair",[this,input](QString key) {
            QString prefix = input ? "srcCh" : "destCh";
            desk.patch(id,{{prefix+"L",key.section('/',0,0).toInt()},{prefix+"R",key.section('/',1,1).toInt()}});
        });
    };
    inPair = pair(true);
    mode = picker("Capture input mode",[this](QString key){ desk.patch(id,{{"inputMode",key}}); });
    outPair = pair(false);
    inlineMix=top;
    extra=inspect ? nullptr : row(nullptr);
    if (extra) rows->addLayout(extra);
    for (auto box : {inPair,mode,outPair}) {
        if (inspector) rows->addWidget(box);
        else {
            box->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);
            box->setFixedWidth(box == mode ? 112 : 90);
            top->addWidget(box);
            switches.append(box);
        }
    }
    auto controls = inspector ? row(nullptr) : top;
    if (inspector) rows->addLayout(controls);
    for (QString key : {"muted","solo","swapLR","mono"}) {
        QString text = key=="muted" ? (inspect ? "MUTE" : "M") : key=="solo" ? (inspect ? "SOLO" : "S") :
            key=="swapLR" ? "L↔R" : "MONO";
        auto b = button(text,key=="swapLR" ? "Swap left and right" : key=="muted" ? "Mute" :
            key=="solo" ? "Solo on this output only" : "Sum stereo to mono",
            [this,key] {
                auto r = lookup(desk.state["routes"].toArray(),id);
                desk.patch(id,{{key,!flag(r,key)}});
            },key=="muted" ? "mute" : "compact");
        b->setMinimumWidth(30);
        b->setCheckable(true);
        controls->addWidget(b);
        toggles.append(b);
        switches.append(b);
    }
}

void Mix::channels(QComboBox* box,bool input,int count,int l,int r) {
    box->setVisible(count>2 || (input && count>0) || l>0 || r>1);
    Options items;
    const QString prefix = input ? "In " : "Out ";
    auto key = [](int a,int b){ return QString::number(a)+"/"+QString::number(b); };
    for (int a=0;a<count;a+=2) {
        int b=std::min(a+1,count-1);
        items.append({key(a,b),prefix+pairName(a,b)});
    }
    if (l>=count || r>=count || l%2 || r!=std::min(l+1,count-1))
        items.append({key(l,r),prefix+pairName(l,r)+" (saved)"});
    fill(box,items,key(l,r));
}

void Mix::sync(const Object& r) {
    if (id!=str(r,"id")) {
        gainTimer.stop();
        id=str(r,"id");
    }
    double db = r["gainDb"].toDouble();
    QSignalBlocker blocked(slider);
    if (!slider->isSliderDown()) {
        double p = db<=0 ? std::pow(std::clamp((db+60)/60,0.,1.),1.55)*75 : 75+db*25/12;
        slider->setValue(qRound(inspector ? (db+60)*2 : p*4));
        slider->setProperty("db",db);
    }
    if (!slider->isSliderDown()) gain->setText(gainText(db));
    int i=0;
    for (auto key : {"muted","solo","swapLR","mono"}) {
        auto b = toggles[i++];
        b->setChecked(flag(r,key));
        highlight(b,flag(r,key));
    }
    const bool input = r["sourceKind"]=="capture";
    mode->setVisible(input);
    if (input) fill(mode,{{"stereo","Stereo pair"},{"mono_l","Left mono"},{"mono_r","Right mono"}},str(r,"inputMode"));
    auto src = lookup(desk.state["inputs"].toArray(),str(r,"sourceEndpointId"));
    if (input) channels(inPair,true,num(src,"channels"),num(r,"srcChL"),num(r,"srcChR"));
    else inPair->hide();
    auto dst = lookup(desk.state["outputs"].toArray(),str(r,"destEndpointId"));
    channels(outPair,false,num(dst,"channels"),num(r,"destChL"),num(r,"destChR"));
    if (!inspector) {
        auto target=(desk.width()<1010 && input) ? extra : inlineMix;
        if (target->indexOf(mode)<0) {
            auto old=target==extra ? inlineMix : extra;
            for (auto w:switches) { old->removeWidget(w); target->addWidget(w); }
        }
    }
}
} // namespace ribbon
