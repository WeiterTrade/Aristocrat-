#pragma once
#include "core/AiDub.h"

#include <QAtomicInt>
#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QWidget>

// Очередь ИИ-озвучки: живёт всё время работы программы (окно можно закрыть — работа идёт),
// сохраняется и продолжается после перезапуска.
class AiDubQueue : public QObject
{
    Q_OBJECT
public:
    struct Item {
        QString file;
        int status = 0;   // 0 ждёт, 1 идёт, 2 готово, 3 ошибка, 4 пропущено
        int stage = -1;
        int pct = 0;
        QString text;     // итог или что делается
    };
    static AiDubQueue *instance();
    const QList<Item> &items() const { return m_items; }
    void add(const QStringList &files);
    void remove(int index);
    void clearFinished();
    void start();
    void pause();
    bool running() const { return m_running; }
    int pending() const;
    bool wasRunning() const;   // работала при прошлом закрытии программы
    QString eta() const;       // «≈ 1 ч 20 мин» для текущего фильма

signals:
    void changed();
    void itemDone(const QString &file, bool ok, const QString &text);
    void modelsNeeded();       // нет моделей — окно предложит скачать

private:
    AiDubQueue();
    void save();
    void next();
    QList<Item> m_items;
    bool m_running = false;
    QAtomicInt m_stop{0};
    int m_current = -1;
    QElapsedTimer m_clock;
};

class QTableWidget;
class QLabel;
class QPushButton;

// Окно «ИИ-озвучка»: очередь фильмов, ход по этапам, настройки, загрузка моделей
class AiDubWindow : public QWidget
{
    Q_OBJECT
public:
    static void open(QWidget *parent, const QStringList &files = {});

private:
    explicit AiDubWindow(QWidget *parent);
    void refresh();
    void refreshModels();
    void downloadModels();
    QWidget *buildSettings();
    QTableWidget *m_table;
    QLabel *m_models;
    QPushButton *m_download;
    QPushButton *m_start;
    QLabel *m_summary;
};
