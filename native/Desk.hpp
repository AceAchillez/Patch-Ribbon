#pragma once

#if defined(__APPLE__) && defined(__aarch64__)
#include <arm_acle.h> // Qt 6.8 uses __yield in its atomic helpers.
#endif
#include <QtWidgets/QtWidgets>
#include <functional>

namespace ribbon {
using Object = QJsonObject;
using Array = QJsonArray;
using Action = std::function<void()>;

struct Engine {
    virtual ~Engine() = default;
    virtual Object state() = 0;
    virtual Object meters() = 0;
    virtual void command(const Object&) = 0;
    virtual void visibility(bool) {}
    virtual void activate() {}
    virtual void tick(bool) {}
    virtual bool hasMeters() const { return true; }
    Action toggleMute, reopen;
};

inline QString str(const Object& o, const QString& k) { return o.value(k).toString(); }
inline int num(const Object& o, const QString& k) { return o.value(k).toInt(); }
inline bool flag(const Object& o, const QString& k) { return o.value(k).toBool(); }
inline QString rate(int n) { return QString::number(n / 1000., 'f', 1) + "k"; }
inline QString pairName(int l, int r) {
    return QString::number(l + 1) + (l == r ? QString() : "/" + QString::number(r + 1));
}
Object lookup(const Array& items, const QString& id);
QString sourceKey(const Object& src);
bool matchesSource(const Object& src, const Object& route);
QList<Object> sources(const Object& state, bool offline);
Object destination(const Array& outputs, QString choice, QString original = {});
bool isPatchCable(const Object& endpoint);
QString endpointBadge(const Object& endpoint, bool bracketed = false);
Object preferredVirtualCable(const Array& outputs);
QString statusText(const Object& route);
QColor tone(const Object& route);
QPushButton* button(QString text, QString tip, Action click, QString style = {});
QLabel* label(QString text, QString style = {});
QComboBox* picker(QString name, std::function<void(QString)> select);
using Options = QList<QPair<QString,QString>>;
void fill(QComboBox* box, const Options& values, QString selected);
QHBoxLayout* row(QWidget* parent, int margin = 0, int gap = 6);
QVBoxLayout* stack(QWidget* parent, int margin = 0, int gap = 6);
QFrame* panel(QString style);
void highlight(QWidget* item, bool on);
void applyTheme();

class Meter final : public QWidget {
    struct Channel { double peak = -60, rms = -60, hold = -60, until = 0; };
    Channel channels[2];
    QString caption;
    int stage;
    bool clip = false;
    QElapsedTimer clock;
    double last = 0;
    Action clear;
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
public:
    enum { Input, Output, Bus };
    Meter(int stage, Action clear);
    void title(QString text, bool clipped = false);
    void updateFrame(const Array& levels);
};

class RouteCard;
class Matrix;
class Rail;

class Desk final : public QWidget {
    Engine& engine;
    QTimer inventory, animation, toastTimer;
    QSystemTrayIcon* tray = nullptr;
    QAction* trayMute = nullptr;
    QPushButton *simple, *matrix, *mute, *undo, *create, *clear, *clips, *save, *cablesBtn;
    QList<QPushButton*> scenes;
    QLabel *live, *trace, *health, *brand, *warning, *toast;
    QComboBox *source, *output;
    QWidget *quick, *recipes, *buses, *toastBar;
    QStackedWidget* pages;
    QVBoxLayout* cards;
    QHash<QString,RouteCard*> strips;
    QHash<QString,Meter*> sums;
    QList<QPushButton*> presets;
    Rail* rail;
    Matrix* grid;
    QPointer<QDialog> dialog;
    QPointer<QDialog> cableDialog;
    QPointer<QCheckBox> restore;
    Action syncCableDialog;
    int liveCount = -1;
    bool showing = false, pending = false, notified = false;
    QString choice, sourceId;
    void scene(int slot, bool edit);
    void settings();
    void cables();
    void setPage(bool matrix);
    void updateVisibility();
    void quickOptions();
    void refresh();
    void render();
    void paintLevels();
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    void changeEvent(QEvent*) override;
    void closeEvent(QCloseEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dropEvent(QDropEvent*) override;
    bool eventFilter(QObject*,QEvent*) override;
    void setupTray();
    void setupSimple();
    void showToast(QString text);
    void showEditor(QDialog*);
    void recipe(int index);
public:
    explicit Desk(Engine&, bool withTray = true);
    ~Desk() override;
    Object state;
    QString selected;
    void send(QString cmd, Object args = {}, QString notice = {});
    void patch(QString id, Object values);
    void select(QString id);
    void add(Object src, Object dest = {}, int left = 0, int right = -1);
    void remove(QString id);
    void clearRoutes();
    void open();
    Object target(Object src = {}) const;
    QIcon appIcon(const QString& path);
private:
    QHash<QString,QIcon> icons;
};

class RouteCard final : public QFrame {
    Desk& desk;
    QString id;
    QLabel *name, *kind, *status, *icon;
    class SignalLine* line;
    QComboBox *out;
    QPushButton *pause;
    Meter *in, *post;
    QWidget *alerts;
    class Mix* mix;
    Object previous;
    void mousePressEvent(QMouseEvent*) override;
public:
    RouteCard(Desk&, QString id);
    void sync(const Object&);
    void levels(const Array&);
};

class Rail final : public QFrame {
    Desk& desk;
    QLineEdit* search;
    QListWidget* list;
    QList<QPushButton*> tabs;
    int category = 0;
    bool idle = false;
    Array last;
public:
    explicit Rail(Desk&);
    void sync(bool force = false);
    void peaks(const Object&);
};

class Matrix final : public QWidget {
    Desk& desk;
    class GridModel* model;
    QTableView* table;
    QPushButton *expand, *clear, *remove;
    QLabel *name, *details, *status;
    class Mix* mix;
    QComboBox* routeList;
    void activate(QModelIndex);
public:
    explicit Matrix(Desk&);
    void sync();
};

class Mix final : public QWidget {
    Desk& desk;
    QString id;
    QSlider* slider;
    QPushButton* gain;
    QComboBox *inPair, *mode, *outPair;
    QList<QPushButton*> toggles;
    bool inspector;
    QTimer gainTimer;
    double pendingGain = 0;
    void commitGain();
    QHBoxLayout *inlineMix, *extra;
    QList<QWidget*> switches;
    void channels(QComboBox*, bool input, int count, int l, int r);
public:
    Mix(Desk&, bool inspector);
    void sync(const Object&);
};
} // namespace ribbon
