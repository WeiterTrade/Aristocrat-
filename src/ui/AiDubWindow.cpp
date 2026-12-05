#include "AiDubWindow.h"
#include "Frameless.h"
#include "Widgets.h"
#include "core/I18n.h"
#include "core/Task.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSharedPointer>
#include <QSpinBox>
#include <QTableWidget>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

// ============================== очередь ==============================

AiDubQueue *AiDubQueue::instance()
{
    static AiDubQueue *q = new AiDubQueue;
    return q;
}

AiDubQueue::AiDubQueue()
{
    const QJsonArray arr = QJsonDocument::fromJson(QSettings().value(QStringLiteral("aidub/queue")).toByteArray()).array();
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        Item it;
        it.file = o.value(QStringLiteral("file")).toString();
        it.status = o.value(QStringLiteral("status")).toInt();
        it.text = o.value(QStringLiteral("text")).toString();
        if (it.status == 1)
            it.status = 0;   // шла при закрытии — продолжится с сохранённого этапа
        m_items << it;
    }
}

void AiDubQueue::save()
{
    QJsonArray arr;
    for (const Item &it : m_items)
        arr.append(QJsonObject{{QStringLiteral("file"), it.file}, {QStringLiteral("status"), it.status}, {QStringLiteral("text"), it.text}});
    QSettings q;
    q.setValue(QStringLiteral("aidub/queue"), QJsonDocument(arr).toJson(QJsonDocument::Compact));
    q.setValue(QStringLiteral("aidub/running"), m_running);
}

bool AiDubQueue::wasRunning() const { return QSettings().value(QStringLiteral("aidub/running"), false).toBool() && pending() > 0; }

int AiDubQueue::pending() const
{
    int n = 0;
    for (const Item &it : m_items)
        n += (it.status == 0 || it.status == 1) ? 1 : 0;
    return n;
}

void AiDubQueue::add(const QStringList &files)
{
    for (const QString &f : files) {
        bool dup = false;
        for (const Item &it : m_items)
            dup |= QFileInfo(it.file) == QFileInfo(f) && (it.status == 0 || it.status == 1);
        if (dup)
            continue;
        Item it;
        it.file = f;
        m_items << it;
    }
    save();
    emit changed();
}

void AiDubQueue::remove(int index)
{
    if (index < 0 || index >= m_items.size() || index == m_current)
        return;
    m_items.removeAt(index);
    if (m_current > index)
        --m_current;
    save();
    emit changed();
}

void AiDubQueue::clearFinished()
{
    for (int i = m_items.size() - 1; i >= 0; --i)
        if (m_items[i].status >= 2 && i != m_current)
            m_items.removeAt(i);
    save();
    emit changed();
}

void AiDubQueue::start()
{
    if (m_running)
        return;
    if (!AiDub::missingModels(AiDub::Settings::load()).isEmpty()) {
        emit modelsNeeded();
        return;
    }
    m_running = true;
    m_stop = 0;
    save();
    emit changed();
    next();
}

void AiDubQueue::pause()
{
    m_stop = 1;   // текущий этап прервётся, всё готовое сохранено
    m_running = false;
    save();
    emit changed();
}

QString AiDubQueue::eta() const
{
    if (m_current < 0 || m_current >= m_items.size())
        return {};
    const Item &it = m_items[m_current];
    const double done = (qMax(0, it.stage) * 100.0 + it.pct) / (AiDub::StageCount * 100.0);
    const qint64 ms = m_clock.isValid() ? m_clock.elapsed() : 0;
    if (done < 0.03 || ms < 60000)
        return {};
    const qint64 left = qint64(ms * (1.0 - done) / done / 60000);
    return left >= 60 ? T("≈ %1 ч %2 мин").arg(left / 60).arg(left % 60) : T("≈ %1 мин").arg(qMax<qint64>(1, left));
}

void AiDubQueue::next()
{
    if (!m_running)
        return;
    m_current = -1;
    for (int i = 0; i < m_items.size(); ++i)
        if (m_items[i].status == 0) {
            m_current = i;
            break;
        }
    if (m_current < 0) {
        m_running = false;
        save();
        emit changed();
        return;
    }
    Item &it = m_items[m_current];
    it.status = 1;
    it.stage = 0;
    it.pct = 0;
    it.text.clear();
    m_clock.start();
    save();
    emit changed();
    const QString file = it.file;
    const AiDub::Settings s = AiDub::Settings::load();
    QPointer<AiDubQueue> self(this);
    auto *th = QThread::create([this, self, file, s] {
        AiDub::Hooks h;
        h.progress = [self, file](int stage, int pct, const QString &text) {
            QMetaObject::invokeMethod(self, [self, file, stage, pct, text] {
                if (!self || self->m_current < 0 || self->m_items[self->m_current].file != file)
                    return;
                Item &x = self->m_items[self->m_current];
                x.stage = stage;
                x.pct = pct;
                if (!text.isEmpty())
                    x.text = text;
                emit self->changed();
            }, Qt::QueuedConnection);
        };
        h.cancelled = [this] { return m_stop.loadRelaxed() != 0; };
        QString note;
        const bool ok = AiDub::process(file, s, h, &note);
        const bool stopped = m_stop.loadRelaxed() != 0;
        QMetaObject::invokeMethod(self, [self, file, ok, note, stopped] {
            if (!self)
                return;
            const int idx = self->m_current;
            self->m_current = -1;
            if (idx >= 0 && idx < self->m_items.size() && self->m_items[idx].file == file) {
                Item &x = self->m_items[idx];
                if (stopped && !ok) {
                    x.status = 0;
                    x.text = T("на паузе — продолжится с сохранённого этапа");
                } else {
                    x.status = ok ? (note.contains(T("пропущено")) || note.contains(T("нечего")) ? 4 : 2) : 3;
                    x.text = note;
                    emit self->itemDone(file, ok, note);
                }
            }
            self->save();
            emit self->changed();
            self->next();
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start(QThread::LowPriority);
}

// ============================== окно ==============================

static QPointer<FramedDialog> s_window;

void AiDubWindow::open(QWidget *parent, const QStringList &files)
{
    if (!files.isEmpty())
        AiDubQueue::instance()->add(files);
    if (!s_window) {
        auto *d = new FramedDialog(parent ? parent->window() : nullptr);
        d->setAttribute(Qt::WA_DeleteOnClose);
        d->setWindowTitle(T("ИИ-озвучка — русский и казахский перевод"));
        d->setMinimizable();
        d->resize(1100, 760);
        auto *lay = d->contentLayout();
        lay->setContentsMargins(0, 0, 0, 0);
        lay->addWidget(new AiDubWindow(d));
        s_window = d;
    }
    s_window->show();
    s_window->raise();
    s_window->activateWindow();
}

AiDubWindow::AiDubWindow(QWidget *parent)
    : QWidget(parent)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(22, 16, 22, 16);
    root->setSpacing(10);
    auto *intro = new QLabel(T("Нейросеть распознаёт речь фильма, переводит её и озвучивает. Перевод вшивается в тот же MKV "
                               "дополнительной дорожкой «Русский (ИИ)» / «Казахский (ИИ)» — видео, главы, оригинальный звук и "
                               "субтитры не меняются. Всё работает на этом компьютере, без интернета (кроме первой загрузки моделей)."),
                             this);
    intro->setObjectName(QStringLiteral("Muted"));
    intro->setWordWrap(true);
    root->addWidget(intro);

    auto *top = new QHBoxLayout;
    auto *addFiles = Ui::primaryButton(T("Добавить фильмы…"), this);
    auto *addFolder = new QPushButton(T("Добавить папку…"), this);
    m_start = Ui::primaryButton(T("Начать"), this);
    auto *remove = new QPushButton(T("Убрать выбранное"), this);
    auto *clear = new QPushButton(T("Убрать готовые"), this);
    auto *log = new QPushButton(T("Журнал фильма"), this);
    top->addWidget(addFiles);
    top->addWidget(addFolder);
    top->addStretch();
    top->addWidget(log);
    top->addWidget(remove);
    top->addWidget(clear);
    top->addWidget(m_start);
    root->addLayout(top);

    m_table = new QTableWidget(0, 4, this);
    m_table->setHorizontalHeaderLabels({T("Фильм"), T("Этап"), T("Ход"), T("Состояние")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_table->setColumnWidth(1, 130);
    m_table->setColumnWidth(2, 160);
    m_table->verticalHeader()->hide();
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    root->addWidget(m_table, 1);
    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("Muted"));
    root->addWidget(m_summary);

    root->addWidget(buildSettings());

    auto *modelsRow = new QHBoxLayout;
    m_models = new QLabel(this);
    m_models->setWordWrap(true);
    m_download = new QPushButton(T("Скачать модели"), this);
    modelsRow->addWidget(m_models, 1);
    modelsRow->addWidget(m_download);
    root->addLayout(modelsRow);

    AiDubQueue *q = AiDubQueue::instance();
    connect(q, &AiDubQueue::changed, this, &AiDubWindow::refresh);
    connect(q, &AiDubQueue::modelsNeeded, this, &AiDubWindow::downloadModels);
    connect(addFiles, &QPushButton::clicked, this, [this] {
        const QStringList f = QFileDialog::getOpenFileNames(this, T("Фильмы для озвучки"), QSettings().value(QStringLiteral("aidub/lastDir")).toString(),
                                                            T("Видео (*.mkv *.mp4 *.avi *.mov *.m4v *.webm);;Все файлы (*)"));
        if (f.isEmpty())
            return;
        QSettings().setValue(QStringLiteral("aidub/lastDir"), QFileInfo(f.first()).absolutePath());
        AiDubQueue::instance()->add(f);
    });
    connect(addFolder, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, T("Папка с фильмами (вместе с подпапками)"),
                                                            QSettings().value(QStringLiteral("aidub/lastDir")).toString());
        if (d.isEmpty())
            return;
        QSettings().setValue(QStringLiteral("aidub/lastDir"), d);
        QStringList files;
        QDirIterator it(d, {QStringLiteral("*.mkv"), QStringLiteral("*.mp4")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString f = it.next();
            if (!QFileInfo(f).fileName().startsWith(QLatin1Char('.')) && !f.contains(QLatin1String("-trailer")))
                files << f;
        }
        files.sort();
        AiDubQueue::instance()->add(files);
    });
    connect(m_start, &QPushButton::clicked, this, [] {
        AiDubQueue *q = AiDubQueue::instance();
        if (q->running())
            q->pause();
        else
            q->start();
    });
    connect(remove, &QPushButton::clicked, this, [this] {
        QList<int> rows;
        for (const auto &r : m_table->selectionModel()->selectedRows())
            rows << r.row();
        std::sort(rows.begin(), rows.end(), std::greater<int>());
        for (int r : rows)
            AiDubQueue::instance()->remove(r);
    });
    connect(clear, &QPushButton::clicked, this, [] { AiDubQueue::instance()->clearFinished(); });
    connect(log, &QPushButton::clicked, this, [this] {
        const int r = m_table->currentRow();
        if (r < 0 || r >= AiDubQueue::instance()->items().size())
            return;
        const QString f = AiDub::logFile(AiDubQueue::instance()->items()[r].file);
        if (QFileInfo::exists(f))
            QDesktopServices::openUrl(QUrl::fromLocalFile(f));
        else
            Ui::message(this, T("Журнал"), T("По этому фильму журнала пока нет."));
    });
    connect(m_download, &QPushButton::clicked, this, &AiDubWindow::downloadModels);
    refresh();
    refreshModels();
}

QWidget *AiDubWindow::buildSettings()
{
    auto *box = new QFrame(this);
    box->setObjectName(QStringLiteral("SidePanel"));
    box->setAttribute(Qt::WA_StyledBackground);
    auto *g = new QGridLayout(box);
    g->setContentsMargins(16, 12, 16, 12);
    g->setHorizontalSpacing(14);
    g->setVerticalSpacing(8);
    const AiDub::Settings s = AiDub::Settings::load();

    auto *ru = new QCheckBox(T("Русский"), box);
    auto *kk = new QCheckBox(T("Казахский"), box);
    ru->setChecked(s.langs.contains(QStringLiteral("ru")));
    kk->setChecked(s.langs.contains(QStringLiteral("kk")));
    auto *langs = new QHBoxLayout;
    langs->addWidget(ru);
    langs->addWidget(kk);
    langs->addStretch();
    g->addWidget(new QLabel(T("Языки:"), box), 0, 0);
    g->addLayout(langs, 0, 1);

    auto *voiceRu = new QComboBox(box);
    voiceRu->addItem(T("Автоматически: мужчины — мужским, женщины — женским"), QStringLiteral("auto"));
    voiceRu->addItem(T("Дмитрий (мужской)"), QStringLiteral("dmitri"));
    voiceRu->addItem(T("Денис (мужской)"), QStringLiteral("denis"));
    voiceRu->addItem(T("Руслан (мужской)"), QStringLiteral("ruslan"));
    voiceRu->addItem(T("Ирина (женский)"), QStringLiteral("irina"));
    voiceRu->setCurrentIndex(qMax(0, voiceRu->findData(s.voiceRu)));
    auto *voiceRuMale = new QComboBox(box);
    voiceRuMale->addItem(T("Дмитрий"), QStringLiteral("dmitri"));
    voiceRuMale->addItem(T("Денис"), QStringLiteral("denis"));
    voiceRuMale->addItem(T("Руслан"), QStringLiteral("ruslan"));
    voiceRuMale->setCurrentIndex(qMax(0, voiceRuMale->findData(s.voiceRuMale)));
    voiceRuMale->setToolTip(T("Мужской голос в автоматическом режиме; женский — Ирина"));
    auto *maleLabel = new QLabel(T("мужской:"), box);
    auto *voiceRuRow = new QHBoxLayout;
    voiceRuRow->setContentsMargins(0, 0, 0, 0);
    voiceRuRow->addWidget(voiceRu, 1);
    voiceRuRow->addWidget(maleLabel);
    voiceRuRow->addWidget(voiceRuMale);
    auto syncMale = [voiceRu, voiceRuMale, maleLabel]() {
        const bool autoMode = voiceRu->currentData().toString() == QLatin1String("auto");
        voiceRuMale->setVisible(autoMode);
        maleLabel->setVisible(autoMode);
    };
    syncMale();
    connect(voiceRu, QOverload<int>::of(&QComboBox::currentIndexChanged), box, syncMale);
    auto *voiceKk = new QComboBox(box);
    voiceKk->addItem(T("Автоматически (Iseke — мужской, Raya — женский)"), QStringLiteral("auto"));
    voiceKk->addItem(T("ISSAI (лучшее качество)"), QStringLiteral("issai"));
    voiceKk->addItem(T("Iseke"), QStringLiteral("iseke"));
    voiceKk->addItem(T("Raya"), QStringLiteral("raya"));
    voiceKk->setCurrentIndex(qMax(0, voiceKk->findData(s.voiceKk)));
    g->addWidget(new QLabel(T("Голос (русский):"), box), 1, 0);
    g->addLayout(voiceRuRow, 1, 1);
    g->addWidget(new QLabel(T("Голос (казахский):"), box), 2, 0);
    g->addWidget(voiceKk, 2, 1);

    auto *speed = new QDoubleSpinBox(box);
    speed->setRange(0.8, 1.3);
    speed->setSingleStep(0.05);
    speed->setValue(s.speed);
    speed->setSuffix(QStringLiteral("×"));
    auto *duck = new QSpinBox(box);
    duck->setRange(4, 30);
    duck->setValue(s.duckDb);
    duck->setSuffix(T(" дБ"));
    g->addWidget(new QLabel(T("Темп голоса:"), box), 3, 0);
    g->addWidget(speed, 3, 1);
    g->addWidget(new QLabel(T("Приглушать оригинал на:"), box), 4, 0);
    g->addWidget(duck, 4, 1);

    auto *whisper = new QComboBox(box);
    whisper->addItem(T("Whisper large-v3-turbo — точнее (1,6 ГБ)"), QStringLiteral("large-v3-turbo"));
    whisper->addItem(T("Whisper small — быстрее, для слабых ПК (0,5 ГБ)"), QStringLiteral("small"));
    whisper->setCurrentIndex(qMax(0, whisper->findData(s.whisper)));
    auto *llm = new QComboBox(box);
    llm->addItem(T("Qwen2.5 3B — быстрее (1,9 ГБ)"), QStringLiteral("qwen2.5-3b"));
    llm->addItem(T("Qwen2.5 7B — лучше перевод, медленнее (4,7 ГБ)"), QStringLiteral("qwen2.5-7b"));
    llm->setCurrentIndex(qMax(0, llm->findData(s.llm)));
    g->addWidget(new QLabel(T("Распознавание:"), box), 0, 2);
    g->addWidget(whisper, 0, 3);
    g->addWidget(new QLabel(T("Перевод:"), box), 1, 2);
    g->addWidget(llm, 1, 3);

    auto *gpu = new QCheckBox(T("Перевод на видеокарте (Vulkan: NVIDIA, AMD, Intel)"), box);
    gpu->setChecked(s.useGpu);
    auto *subs = new QCheckBox(T("Субтитры с переводом (.ru.srt и дорожка в MKV)"), box);
    subs->setChecked(s.subtitles);
    auto *replace = new QCheckBox(T("Если дорожка ИИ уже есть — заменить (иначе пропустить)"), box);
    replace->setChecked(s.replaceExisting);
    auto *real = new QCheckBox(T("Пропускать фильмы с настоящей русской дорожкой"), box);
    real->setChecked(s.skipRealRussian);
    auto *def = new QCheckBox(T("Сделать перевод дорожкой по умолчанию"), box);
    def->setChecked(s.makeDefault);
    auto *backup = new QCheckBox(T("Сохранять копию исходного файла (.bak)"), box);
    backup->setChecked(s.backup);
    g->addWidget(gpu, 2, 2, 1, 2);
    g->addWidget(subs, 3, 2, 1, 2);
    g->addWidget(replace, 4, 2, 1, 2);
    g->addWidget(real, 5, 2, 1, 2);
    g->addWidget(def, 5, 0, 1, 2);
    g->addWidget(backup, 6, 0, 1, 2);
    auto *cpuHint = new QLabel(T("Распознавание идёт на процессоре, перевод — на видеокарте. На ноутбуке без отдельной видеокарты "
                                 "двухчасовой фильм может занять несколько часов; на RTX 2060/3060 — около получаса–часа."),
                               box);
    cpuHint->setObjectName(QStringLiteral("Muted"));
    cpuHint->setWordWrap(true);
    g->addWidget(cpuHint, 6, 2, 1, 2);
    g->setColumnStretch(1, 1);
    g->setColumnStretch(3, 1);

    auto saveAll = [=] {
        AiDub::Settings n = AiDub::Settings::load();
        n.langs.clear();
        if (ru->isChecked())
            n.langs << QStringLiteral("ru");
        if (kk->isChecked())
            n.langs << QStringLiteral("kk");
        if (n.langs.isEmpty()) {
            n.langs << QStringLiteral("ru");
            ru->setChecked(true);
        }
        n.voiceRu = voiceRu->currentData().toString();
        n.voiceKk = voiceKk->currentData().toString();
        n.voiceRuMale = voiceRuMale->currentData().toString();
        n.speed = speed->value();
        n.duckDb = duck->value();
        n.whisper = whisper->currentData().toString();
        n.llm = llm->currentData().toString();
        n.useGpu = gpu->isChecked();
        n.subtitles = subs->isChecked();
        n.replaceExisting = replace->isChecked();
        n.skipRealRussian = real->isChecked();
        n.makeDefault = def->isChecked();
        n.backup = backup->isChecked();
        n.save();
        refreshModels();
    };
    for (QCheckBox *c : {ru, kk, gpu, subs, replace, real, def, backup})
        connect(c, &QCheckBox::toggled, this, saveAll);
    for (QComboBox *c : {voiceRu, voiceRuMale, voiceKk, whisper, llm})
        connect(c, QOverload<int>::of(&QComboBox::currentIndexChanged), this, saveAll);
    connect(speed, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, saveAll);
    connect(duck, QOverload<int>::of(&QSpinBox::valueChanged), this, saveAll);
    return box;
}

void AiDubWindow::refresh()
{
    AiDubQueue *q = AiDubQueue::instance();
    const auto &items = q->items();
    m_table->setRowCount(items.size());
    for (int i = 0; i < items.size(); ++i) {
        const auto &it = items[i];
        auto set = [&](int col, const QString &text) {
            QTableWidgetItem *cell = m_table->item(i, col);
            if (!cell) {
                cell = new QTableWidgetItem;
                m_table->setItem(i, col, cell);
            }
            cell->setText(text);
            cell->setToolTip(col == 0 ? QDir::toNativeSeparators(it.file) : text);
        };
        set(0, QFileInfo(it.file).completeBaseName());
        static const QStringList status{T("ждёт"), QString(), T("готово"), T("ошибка"), T("пропущено")};
        if (it.status == 1) {
            set(1, QStringLiteral("%1/%2 %3").arg(it.stage + 1).arg(AiDub::StageCount).arg(AiDub::stageName(it.stage)));
            set(2, QStringLiteral("%1%").arg(it.pct) + (q->eta().isEmpty() ? QString() : QStringLiteral(" · ") + q->eta()));
        } else {
            set(1, status.value(it.status));
            set(2, QString());
        }
        set(3, it.text);
    }
    m_start->setText(q->running() ? T("Пауза") : T("Начать"));
    m_summary->setText(q->pending() ? T("В очереди: %1. Окно можно закрыть или свернуть — работа продолжится; после перезапуска "
                                        "программы задание продолжится с последнего готового этапа.")
                                          .arg(q->pending())
                                    : T("Очередь пуста. Добавьте фильмы."));
}

void AiDubWindow::refreshModels()
{
    QString why;
    if (!AiDub::toolsReady(&why)) {
        m_models->setText(T("В этой сборке нет модулей ИИ-озвучки (%1). Обновите программу.").arg(why));
        m_download->setEnabled(false);
        return;
    }
    const QList<AiDub::ModelFile> miss = AiDub::missingModels(AiDub::Settings::load());
    qint64 total = 0;
    for (const auto &m : miss)
        total += m.size;
    if (miss.isEmpty()) {
        m_models->setText(T("Модели скачаны — работа идёт без интернета. Папка: %1").arg(QDir::toNativeSeparators(AiDub::modelsDir())));
        m_download->setEnabled(false);
    } else {
        m_models->setText(T("Нужно один раз скачать модели: %1 файлов, ≈ %2. Дальше всё работает без интернета.")
                              .arg(miss.size())
                              .arg(formatSize(total)));
        m_download->setEnabled(true);
    }
}

void AiDubWindow::downloadModels()
{
    const QList<AiDub::ModelFile> miss = AiDub::missingModels(AiDub::Settings::load());
    if (miss.isEmpty()) {
        refreshModels();
        return;
    }
    qint64 total = 0;
    for (const auto &m : miss)
        total += m.size;
    if (!Ui::ask(this, T("Модели ИИ-озвучки"),
                 T("Скачать модели (≈ %1)? Они сохранятся в папке данных программы, загрузка продолжится после обрыва связи.")
                     .arg(formatSize(total)),
                 T("Скачать"), T("Отмена")))
        return;
    FramedDialog d(this);
    d.setWindowTitle(T("Загрузка моделей"));
    d.setMinimumWidth(560);
    auto *lay = d.contentLayout();
    lay->setContentsMargins(24, 18, 24, 18);
    auto *state = new QLabel(&d);
    state->setWordWrap(true);
    auto *bar = new QProgressBar(&d);
    bar->setRange(0, 1000);
    auto *cancel = new QPushButton(T("Отмена"), &d);
    lay->addWidget(state);
    lay->addWidget(bar);
    lay->addWidget(cancel, 0, Qt::AlignRight);
    auto stop = QSharedPointer<QAtomicInt>::create(0);
    auto err = QSharedPointer<QString>::create();
    auto ok = QSharedPointer<bool>::create(true);
    connect(cancel, &QPushButton::clicked, &d, [stop] { stop->storeRelaxed(1); });
    QPointer<QLabel> st(state);
    QPointer<QProgressBar> pb(bar);
    Ui::runAsync(&d, [miss, total, stop, err, ok, st, pb] {
        qint64 before = 0;
        const int count = miss.size();
        for (int i = 0; i < count; ++i) {
            const AiDub::ModelFile m = miss[i];
            const QString title = m.title;
            std::function<bool(qint64, qint64)> onProgress = [&before, total, stop, st, pb, title, i, count](qint64 got, qint64) -> bool {
                const qint64 all = before + got;
                QMetaObject::invokeMethod(pb, [st, pb, all, total, title, i, count] {
                    if (pb)
                        pb->setValue(int(qMin<qint64>(1000, all * 1000 / qMax<qint64>(1, total))));
                    if (st)
                        st->setText(T("%1 (%2 из %3): %4 из ≈ %5").arg(title).arg(i + 1).arg(count).arg(formatSize(all)).arg(formatSize(total)));
                }, Qt::QueuedConnection);
                return stop->loadRelaxed() == 0;
            };
            if (!AiDub::download(m, onProgress, err.data())) {
                *ok = false;
                return;
            }
            before += m.size;
        }
    }, [&d] { d.accept(); });
    d.exec();
    refreshModels();
    if (!*ok && stop->loadRelaxed() == 0)
        Ui::message(this, T("Модели ИИ-озвучки"), T("Загрузка прервалась: %1. Нажмите «Скачать модели» ещё раз — она продолжится.").arg(*err));
}
