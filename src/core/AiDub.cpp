#include "AiDub.h"
#include "I18n.h"
#include "Tools.h"
#include "WinPath.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QHostAddress>
#include <QTcpServer>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QtMath>
#include <cmath>
#include <algorithm>
#include <QVector>

namespace AiDub {

// ------------------------------------------------------------------ настройки

Settings Settings::load()
{
    QSettings q;
    Settings s;
    s.langs = q.value(QStringLiteral("aidub/langs"), s.langs).toStringList();
    s.whisper = q.value(QStringLiteral("aidub/whisper"), s.whisper).toString();
    s.llm = q.value(QStringLiteral("aidub/llm"), s.llm).toString();
    s.voiceRu = q.value(QStringLiteral("aidub/voiceRu"), s.voiceRu).toString();
    s.voiceKk = q.value(QStringLiteral("aidub/voiceKk"), s.voiceKk).toString();
    s.voiceRuMale = q.value(QStringLiteral("aidub/voiceRuMale"), s.voiceRuMale).toString();
    // Раньше по умолчанию был один голос — переводим старые настройки по умолчанию на «автоматически» (один раз)
    if (!q.contains(QStringLiteral("aidub/voiceRuMale"))) {
        if (s.voiceRu == QLatin1String("dmitri"))
            s.voiceRu = QStringLiteral("auto");
        if (s.voiceKk == QLatin1String("issai"))
            s.voiceKk = QStringLiteral("auto");
    }
    s.speed = q.value(QStringLiteral("aidub/speed"), s.speed).toDouble();
    s.duckDb = q.value(QStringLiteral("aidub/duckDb"), s.duckDb).toInt();
    s.subtitles = q.value(QStringLiteral("aidub/subtitles"), s.subtitles).toBool();
    s.replaceExisting = q.value(QStringLiteral("aidub/replace"), s.replaceExisting).toBool();
    s.skipRealRussian = q.value(QStringLiteral("aidub/skipRealRu"), s.skipRealRussian).toBool();
    s.makeDefault = q.value(QStringLiteral("aidub/makeDefault"), s.makeDefault).toBool();
    s.backup = q.value(QStringLiteral("aidub/backup"), s.backup).toBool();
    s.useGpu = q.value(QStringLiteral("aidub/gpu"), s.useGpu).toBool();
    if (s.langs.isEmpty())
        s.langs = QStringList{QStringLiteral("ru")};
    return s;
}

void Settings::save() const
{
    QSettings q;
    q.setValue(QStringLiteral("aidub/langs"), langs);
    q.setValue(QStringLiteral("aidub/whisper"), whisper);
    q.setValue(QStringLiteral("aidub/llm"), llm);
    q.setValue(QStringLiteral("aidub/voiceRu"), voiceRu);
    q.setValue(QStringLiteral("aidub/voiceKk"), voiceKk);
    q.setValue(QStringLiteral("aidub/voiceRuMale"), voiceRuMale);
    q.setValue(QStringLiteral("aidub/speed"), speed);
    q.setValue(QStringLiteral("aidub/duckDb"), duckDb);
    q.setValue(QStringLiteral("aidub/subtitles"), subtitles);
    q.setValue(QStringLiteral("aidub/replace"), replaceExisting);
    q.setValue(QStringLiteral("aidub/skipRealRu"), skipRealRussian);
    q.setValue(QStringLiteral("aidub/makeDefault"), makeDefault);
    q.setValue(QStringLiteral("aidub/backup"), backup);
    q.setValue(QStringLiteral("aidub/gpu"), useGpu);
}

// ------------------------------------------------------------------ модели и программы

QString modelsDir()
{
    const QString d = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/ai-models");
    QDir().mkpath(d);
    return d;
}

static QString hf(const QString &repo, const QString &file)
{
    return QStringLiteral("https://huggingface.co/%1/resolve/main/%2").arg(repo, file);
}

static ModelFile piperVoice(const QString &lang, const QString &voice)
{
    // ru_RU-dmitri-medium, kk_KZ-issai-high, kk_KZ-iseke-x_low, kk_KZ-raya-x_low
    QString locale = lang == QLatin1String("kk") ? QStringLiteral("kk_KZ") : QStringLiteral("ru_RU");
    QString quality = QStringLiteral("medium");
    if (lang == QLatin1String("kk"))
        quality = voice == QLatin1String("issai") ? QStringLiteral("high") : QStringLiteral("x_low");
    const QString name = QStringLiteral("%1-%2-%3").arg(locale, voice, quality);
    ModelFile m;
    m.title = T("Голос %1 (%2)").arg(voice, lang == QLatin1String("kk") ? T("казахский") : T("русский"));
    m.url = hf(QStringLiteral("rhasspy/piper-voices"), QStringLiteral("%1/%2/%3/%4/%5.onnx").arg(lang, locale, voice, quality, name));
    m.path = modelsDir() + QStringLiteral("/piper/") + name + QStringLiteral(".onnx");
    m.size = quality == QLatin1String("high") ? 115000000 : quality == QLatin1String("x_low") ? 21000000 : 63000000;
    return m;
}

// Голоса языка: [мужской, женский] в режиме «auto», иначе один выбранный
static QStringList voicesFor(const Settings &s, const QString &lang)
{
    if (lang == QLatin1String("kk"))
        return s.voiceKk == QLatin1String("auto") ? QStringList{QStringLiteral("iseke"), QStringLiteral("raya")} : QStringList{s.voiceKk};
    if (s.voiceRu == QLatin1String("auto"))
        return QStringList{s.voiceRuMale.isEmpty() ? QStringLiteral("dmitri") : s.voiceRuMale, QStringLiteral("irina")};
    return QStringList{s.voiceRu};
}

QList<ModelFile> requiredModels(const Settings &s)
{
    QList<ModelFile> out;
    // Распознавание речи
    ModelFile w;
    const bool small = s.whisper == QLatin1String("small");
    w.title = T("Распознавание речи (Whisper %1)").arg(s.whisper);
    w.url = hf(QStringLiteral("ggerganov/whisper.cpp"), small ? QStringLiteral("ggml-small.bin") : QStringLiteral("ggml-large-v3-turbo.bin"));
    w.path = modelsDir() + (small ? QStringLiteral("/ggml-small.bin") : QStringLiteral("/ggml-large-v3-turbo.bin"));
    w.size = small ? 487601967LL : 1624555275LL;
    if (!qEnvironmentVariableIsEmpty("AIDUB_WHISPER_MODEL"))   // автопроверка сборки: маленькая модель
        w.path = qEnvironmentVariable("AIDUB_WHISPER_MODEL");
    out << w;
    // Поиск речи (Silero VAD)
    ModelFile v;
    v.title = T("Поиск речи (Silero VAD)");
    v.url = hf(QStringLiteral("ggml-org/whisper-vad"), QStringLiteral("ggml-silero-v5.1.2.bin"));
    v.path = modelsDir() + QStringLiteral("/ggml-silero-v5.1.2.bin");
    v.size = 885098;
    out << v;
    // Перевод
    ModelFile l;
    const bool big = s.llm == QLatin1String("qwen2.5-7b");
    l.title = T("Перевод (Qwen2.5 %1)").arg(big ? QStringLiteral("7B") : QStringLiteral("3B"));
    l.url = big ? hf(QStringLiteral("bartowski/Qwen2.5-7B-Instruct-GGUF"), QStringLiteral("Qwen2.5-7B-Instruct-Q4_K_M.gguf"))
                : hf(QStringLiteral("bartowski/Qwen2.5-3B-Instruct-GGUF"), QStringLiteral("Qwen2.5-3B-Instruct-Q4_K_M.gguf"));
    l.path = modelsDir() + (big ? QStringLiteral("/Qwen2.5-7B-Instruct-Q4_K_M.gguf") : QStringLiteral("/Qwen2.5-3B-Instruct-Q4_K_M.gguf"));
    l.size = big ? 4683073536LL : 1929903264LL;
    if (!qEnvironmentVariableIsEmpty("AIDUB_LLM_MODEL"))
        l.path = qEnvironmentVariable("AIDUB_LLM_MODEL");
    out << l;
    // Голоса (модель + её описание .json)
    for (const QString &lang : s.langs)
        for (const QString &voice : voicesFor(s, lang)) {
            ModelFile m = piperVoice(lang, voice);
            ModelFile j = m;
            j.title = m.title + QStringLiteral(" — json");
            j.url += QStringLiteral(".json");
            j.path += QStringLiteral(".json");
            j.size = 6000;
            out << m << j;
        }
    return out;
}

QList<ModelFile> missingModels(const Settings &s)
{
    QList<ModelFile> out;
    for (const ModelFile &m : requiredModels(s))
        if (!QFileInfo::exists(m.path) || QFileInfo(m.path).size() < 1000)
            out << m;
    return out;
}

bool download(const ModelFile &m, const std::function<bool(qint64, qint64)> &progress, QString *error)
{
    QDir().mkpath(QFileInfo(m.path).absolutePath());
    const QString part = m.path + QStringLiteral(".part");
    QString lastError;
    QUrl direct;   // адрес файла после перенаправления (CDN) — докачку просим прямо у него
    // Обрыв — не беда: докачиваем с места обрыва. Сдаёмся только после 8 попыток подряд без единого нового байта.
    for (int fails = 0; fails < 8;) {
        QFile f(part);
        if (!f.open(QIODevice::Append)) {
            if (error)
                *error = T("не удалось записать %1").arg(part);
            return false;
        }
        const qint64 have = f.size();
        QNetworkAccessManager net;
        QNetworkRequest req{have > 0 && direct.isValid() ? direct : QUrl(m.url)};
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setRawHeader("User-Agent", "Aristocrat-Videoconverter");
        if (have > 0)
            req.setRawHeader("Range", "bytes=" + QByteArray::number(have) + "-");
        req.setTransferTimeout(30000);
        QNetworkReply *r = net.get(req);
        QEventLoop loop;
        bool stop = false, started = false, bad = false;
        qint64 total = m.size;
        const auto take = [&] {
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (!started) {
                started = true;
                bad = code >= 300;
                if (code == 200 && have > 0)
                    f.resize(0);   // докачку сервер не дал — файл придёт целиком, пишем с нуля
                const qint64 len = r->header(QNetworkRequest::ContentLengthHeader).toLongLong();
                if (len > 0)
                    total = (code == 206 ? have : 0) + len;
            }
            const QByteArray data = r->readAll();
            if (!bad)
                f.write(data);
        };
        QObject::connect(r, &QNetworkReply::readyRead, &loop, [&] {
            take();
            if (progress && !progress(f.size(), total)) {
                stop = true;
                r->abort();
            }
        });
        QObject::connect(r, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        take();
        f.flush();
        const qint64 now = f.size();
        f.close();
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = r->error() == QNetworkReply::NoError && !bad;
        const QString why = r->errorString();
        if (!bad && started)
            direct = r->url();
        else
            direct = QUrl();   // ссылка CDN устарела — в следующий раз снова через основной адрес
        r->deleteLater();
        if (stop) {
            if (error)
                *error = T("отменено");
            return false;
        }
        if (ok || code == 416) {   // 416 — всё уже скачано
            QFile::remove(m.path);
            if (!QFile::rename(part, m.path)) {
                if (error)
                    *error = T("не удалось записать %1").arg(m.path);
                return false;
            }
            return true;
        }
        lastError = QFileInfo(m.path).fileName() + QStringLiteral(": ") + (code > 0 ? QStringLiteral("HTTP %1 — %2").arg(code).arg(why) : why);
        if (now > have)
            fails = 0;   // что-то скачалось — продолжаем без счёта попыток
        else
            ++fails;
        QThread::sleep(fails > 2 ? 5 : 1);
    }
    if (error)
        *error = lastError.isEmpty() ? T("сервер не отвечает") : lastError;
    return false;
}

static QString aiTool(const QString &name, const QString &sub)
{
    return Tools::findExecutable(name, {QStringLiteral("ai/") + sub, QStringLiteral("ai")});
}
QString whisperCli() { return aiTool(QStringLiteral("whisper-cli"), QStringLiteral("whisper")); }
QString llamaServer() { return aiTool(QStringLiteral("llama-server"), QStringLiteral("llama")); }
QString piper() { return aiTool(QStringLiteral("piper"), QStringLiteral("piper")); }

bool toolsReady(QString *why)
{
    QStringList miss;
    if (whisperCli().isEmpty())
        miss << QStringLiteral("whisper-cli");
    if (llamaServer().isEmpty())
        miss << QStringLiteral("llama-server");
    if (piper().isEmpty())
        miss << QStringLiteral("piper");
    if (!Tools::hasFfmpeg())
        miss << QStringLiteral("ffmpeg");
    if (why)
        *why = miss.join(QStringLiteral(", "));
    return miss.isEmpty();
}

QString stageName(int stage)
{
    switch (stage) {
    case Audio: return T("звук");
    case Recognize: return T("распознавание");
    case Translate: return T("перевод");
    case Speak: return T("озвучка");
    case Mix: return T("сведение");
    case Embed: return T("вшивание");
    default: return QString();
    }
}

// ------------------------------------------------------------------ служебное

QString workDir(const QString &file)
{
    const QFileInfo fi(file);
    const QByteArray key = (fi.absoluteFilePath() + QString::number(fi.size())).toUtf8();
    // Рабочая папка должна открываться программами ИИ: если путь с кириллицей и коротких имён нет — латинская папка
    QString root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/ai-dub");
    QDir().mkpath(root);
    if (!WinPath::isAscii(WinPath::forTool(root))) {
        const QString a = WinPath::asciiRoot();
        if (!a.isEmpty())
            root = a + QStringLiteral("/ai-dub");
    }
    const QString d = root + QLatin1Char('/') + QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex().left(16));
    QDir().mkpath(d);
    return d;
}

QString logFile(const QString &file) { return workDir(file) + QStringLiteral("/log.txt"); }

namespace {

struct Ctx {
    QString file, dir;
    Settings s;
    Hooks hooks;
    void log(const QString &line) const
    {
        QFile f(dir + QStringLiteral("/log.txt"));
        if (f.open(QIODevice::Append | QIODevice::Text))
            f.write((QDateTime::currentDateTime().toString(QStringLiteral("dd.MM HH:mm:ss ")) + line + QLatin1Char('\n')).toUtf8());
    }
    void report(int stage, int pct, const QString &text = QString()) const
    {
        if (hooks.progress)
            hooks.progress(stage, qBound(0, pct, 100), text);
    }
    bool cancelled() const { return hooks.cancelled && hooks.cancelled(); }
    QString path(const QString &name) const { return dir + QLatin1Char('/') + name; }
};

// Запустить программу и дождаться; построчный вывод — в onLine. Отмена — убить процесс.
bool run(const Ctx &c, const QString &exe, const QStringList &args, const std::function<void(const QString &)> &onLine = {},
         QString *output = nullptr, const QByteArray &input = QByteArray(), const QProcessEnvironment &env = QProcessEnvironment())
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    if (!env.isEmpty())
        p.setProcessEnvironment(env);
    p.setWorkingDirectory(QFileInfo(exe).absolutePath());
    c.log(QStringLiteral("> %1 %2").arg(QFileInfo(exe).fileName(), args.join(QLatin1Char(' '))));
    p.start(exe, args);
    if (!p.waitForStarted(30000)) {
        c.log(QStringLiteral("не запустилось: ") + p.errorString());
        return false;
    }
    if (!input.isEmpty()) {
        p.write(input);
        p.closeWriteChannel();
    }
    QByteArray buf;
    QString all;
    while (!p.waitForFinished(500)) {
        buf += p.readAll();
        int nl;
        while ((nl = buf.indexOf('\n')) >= 0 || (nl = buf.indexOf('\r')) >= 0) {
            const QString line = QString::fromUtf8(buf.left(nl)).trimmed();
            buf.remove(0, nl + 1);
            if (line.isEmpty())
                continue;
            if (onLine)
                onLine(line);
            if (all.size() < 200000)
                all += line + QLatin1Char('\n');
        }
        if (c.cancelled()) {
            p.kill();
            p.waitForFinished(5000);
            return false;
        }
        if (p.state() == QProcess::NotRunning)
            break;
    }
    buf += p.readAll();
    for (const QByteArray &l : buf.split('\n')) {
        const QString line = QString::fromUtf8(l).trimmed();
        if (line.isEmpty())
            continue;
        if (onLine)
            onLine(line);
        all += line + QLatin1Char('\n');
    }
    if (output)
        *output = all;
    const bool ok = p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    if (!ok)
        c.log(QStringLiteral("код %1: %2").arg(p.exitCode()).arg(all.right(1500)));
    return ok;
}

QJsonObject probe(const QString &file)
{
    QProcess p;
    p.start(Tools::ffprobe(), {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-print_format"), QStringLiteral("json"),
                               QStringLiteral("-show_streams"), QStringLiteral("-show_format"), QStringLiteral("-show_chapters"), file});
    p.waitForFinished(60000);
    return QJsonDocument::fromJson(p.readAllStandardOutput()).object();
}

struct Track {
    int index = 0;   // номер среди дорожек этого типа (0:a:N)
    QString lang, title;
    bool isDefault = false;
};

QList<Track> tracks(const QJsonObject &info, const QString &type)
{
    QList<Track> out;
    int n = 0;
    for (const QJsonValue &v : info.value(QStringLiteral("streams")).toArray()) {
        const QJsonObject s = v.toObject();
        if (s.value(QStringLiteral("codec_type")).toString() != type)
            continue;
        Track t;
        t.index = n++;
        const QJsonObject tags = s.value(QStringLiteral("tags")).toObject();
        t.lang = tags.value(QStringLiteral("language")).toString();
        t.title = tags.value(QStringLiteral("title")).toString();
        t.isDefault = s.value(QStringLiteral("disposition")).toObject().value(QStringLiteral("default")).toInt() == 1;
        out << t;
    }
    return out;
}

QString aiTitle(const QString &lang) { return lang == QLatin1String("kk") ? QStringLiteral("Казахский (ИИ)") : QStringLiteral("Русский (ИИ)"); }
QString iso3(const QString &lang) { return lang == QLatin1String("kk") ? QStringLiteral("kaz") : QStringLiteral("rus"); }
QString langName(const QString &code)
{
    static const QHash<QString, QString> n{{QStringLiteral("en"), QStringLiteral("English")}, {QStringLiteral("ru"), QStringLiteral("Russian")},
                                           {QStringLiteral("kk"), QStringLiteral("Kazakh")}, {QStringLiteral("de"), QStringLiteral("German")},
                                           {QStringLiteral("fr"), QStringLiteral("French")}, {QStringLiteral("es"), QStringLiteral("Spanish")},
                                           {QStringLiteral("it"), QStringLiteral("Italian")}, {QStringLiteral("pt"), QStringLiteral("Portuguese")},
                                           {QStringLiteral("cs"), QStringLiteral("Czech")}, {QStringLiteral("hu"), QStringLiteral("Hungarian")},
                                           {QStringLiteral("ja"), QStringLiteral("Japanese")}, {QStringLiteral("pl"), QStringLiteral("Polish")},
                                           {QStringLiteral("nl"), QStringLiteral("Dutch")}, {QStringLiteral("uk"), QStringLiteral("Ukrainian")}};
    return n.value(code, code.isEmpty() ? QStringLiteral("the original language") : code);
}

bool writeJson(const QString &path, const QJsonDocument &d)
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(d.toJson(QJsonDocument::Indented));
    return f.commit();
}
QJsonDocument readJson(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()) : QJsonDocument();
}

// ------------------------------------------------------------------ распознавание

struct Segment {
    double start = 0, end = 0;
    QString text;
};

// «Галлюцинации» Whisper: подписи субтитров, благодарности, повторы, неуверенные фразы, не речь
bool junk(const QString &t, double prob, double seconds)
{
    static const QRegularExpression bad(
        QStringLiteral("(субтитр|subtitles by|subtitled by|amara\\.org|thank(s| you) for watching|продолжение следует|"
                       "редактор субтитров|корректор|dimatorzok|subscribe|подписывайтесь|♪|\\[music\\]|\\[музыка\\]|"
                       "\\(music\\)|www\\.|\\.com)"),
        QRegularExpression::CaseInsensitiveOption);
    const QString s = t.trimmed();
    if (s.isEmpty() || bad.match(s).hasMatch())
        return true;
    int letters = 0;
    for (const QChar ch : s)
        letters += ch.isLetter() ? 1 : 0;
    if (letters < 2)
        return true;   // «Ah», «Mmm» и т. п. обычно 2+ буквы; знаки и цифры — не речь
    if (prob < 0.35)
        return true;
    // Слишком много текста для такого отрезка — выдумано. Но Whisper часто сжимает метки времени живой фразы
    // до секунды, поэтому уверенно распознанное не трогаем
    if (seconds > 0 && s.size() / seconds > (prob >= 0.6 ? 80 : 35))
        return true;
    // Стоны и междометия не переводим
    static const QRegularExpression moans(QStringLiteral("^(\\W*(a+h+|o+h+|m+|mm+h*|u+h+|h+m+|ha+|yeah+|oh yeah|ah yes|ugh|wow|o+|a+)\\W*)+$"),
                                          QRegularExpression::CaseInsensitiveOption);
    return moans.match(s).hasMatch();
}

bool recognize(const Ctx &c, const QString &wav, QList<Segment> &segs, QString &lang)
{
    const QString out = c.path(QStringLiteral("asr.json"));
    if (!QFileInfo::exists(c.path(QStringLiteral("segments.json")))) {
        const QList<ModelFile> models = requiredModels(c.s);
        QStringList args{QStringLiteral("-m"), WinPath::forTool(models[0].path), QStringLiteral("-f"), WinPath::forTool(wav), QStringLiteral("-l"), QStringLiteral("auto"),
                         QStringLiteral("-ojf"), QStringLiteral("-of"), WinPath::forTool(c.path(QStringLiteral("asr"))), QStringLiteral("-t"),
                         QString::number(qMax(2, QThread::idealThreadCount() - 1)), QStringLiteral("-pp"), QStringLiteral("-mc"),
                         QStringLiteral("0"), QStringLiteral("--vad"), QStringLiteral("-vm"), WinPath::forTool(models[1].path)};
        static const QRegularExpression pr(QStringLiteral("progress\\s*=\\s*(\\d+)%"));
        if (!run(c, whisperCli(), args, [&c](const QString &l) {
                const auto m = pr.match(l);
                if (m.hasMatch())
                    c.report(Recognize, m.captured(1).toInt());
            }))
            return false;
        const QJsonObject asr = readJson(out).object();
        lang = asr.value(QStringLiteral("result")).toObject().value(QStringLiteral("language")).toString();
        QJsonArray keep;
        QString prev;
        int repeats = 0;
        for (const QJsonValue &v : asr.value(QStringLiteral("transcription")).toArray()) {
            const QJsonObject o = v.toObject();
            const QJsonObject off = o.value(QStringLiteral("offsets")).toObject();
            const double a = off.value(QStringLiteral("from")).toDouble() / 1000.0, b = off.value(QStringLiteral("to")).toDouble() / 1000.0;
            const QString text = o.value(QStringLiteral("text")).toString().trimmed();
            double p = 0;
            int n = 0;
            for (const QJsonValue &tk : o.value(QStringLiteral("tokens")).toArray()) {
                const QJsonObject t = tk.toObject();
                if (t.value(QStringLiteral("text")).toString().startsWith(QLatin1String("[_")))
                    continue;   // служебные метки времени
                p += t.value(QStringLiteral("p")).toDouble();
                ++n;
            }
            const double prob = n ? p / n : 1.0;
            repeats = (text.compare(prev, Qt::CaseInsensitive) == 0) ? repeats + 1 : 0;
            prev = text;
            if (repeats >= 2 || junk(text, prob, b - a)) {
                c.log(QStringLiteral("отброшено [%1–%2] p=%3: %4").arg(a, 0, 'f', 1).arg(b, 0, 'f', 1).arg(prob, 0, 'f', 2).arg(text));
                continue;
            }
            keep.append(QJsonObject{{QStringLiteral("start"), a}, {QStringLiteral("end"), b}, {QStringLiteral("text"), text}});
        }
        writeJson(c.path(QStringLiteral("segments.json")),
                  QJsonDocument(QJsonObject{{QStringLiteral("language"), lang}, {QStringLiteral("segments"), keep}}));
    }
    const QJsonObject d = readJson(c.path(QStringLiteral("segments.json"))).object();
    lang = d.value(QStringLiteral("language")).toString();
    segs.clear();
    for (const QJsonValue &v : d.value(QStringLiteral("segments")).toArray()) {
        const QJsonObject o = v.toObject();
        segs << Segment{o.value(QStringLiteral("start")).toDouble(), o.value(QStringLiteral("end")).toDouble(),
                        o.value(QStringLiteral("text")).toString()};
    }
    return true;
}

// ------------------------------------------------------------------ перевод (llama-server)

class Llm
{
public:
    explicit Llm(const Ctx &c) : c(c) {}
    ~Llm()
    {
        if (p.state() != QProcess::NotRunning) {
            p.kill();
            p.waitForFinished(5000);
        }
    }
    bool start()
    {
        QTcpServer probePort;
        probePort.listen(QHostAddress::LocalHost, 0);
        port = probePort.serverPort();
        probePort.close();
        const QList<ModelFile> models = requiredModels(c.s);
        QStringList args{QStringLiteral("-m"), WinPath::forTool(models[2].path), QStringLiteral("--host"), QStringLiteral("127.0.0.1"),
                         QStringLiteral("--port"), QString::number(port), QStringLiteral("-c"), QStringLiteral("8192"),
                         QStringLiteral("-ngl"), c.s.useGpu ? QStringLiteral("99") : QStringLiteral("0"), QStringLiteral("-t"),
                         QString::number(qMax(2, QThread::idealThreadCount() - 1)), QStringLiteral("-np"), QStringLiteral("1")};
        c.log(QStringLiteral("> llama-server ") + args.join(QLatin1Char(' ')));
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.setWorkingDirectory(QFileInfo(llamaServer()).absolutePath());
        p.start(llamaServer(), args);
        if (!p.waitForStarted(30000))
            return false;
        // Готов, когда /health отвечает 200 (модель загружена)
        for (int i = 0; i < 600; ++i) {
            if (c.cancelled() || p.state() == QProcess::NotRunning)
                break;
            QByteArray body;
            if (http(QStringLiteral("/health"), QByteArray(), &body, 5000) == 200)
                return true;
            p.waitForFinished(500);
        }
        c.log(QStringLiteral("llama-server не запустился: ") + QString::fromUtf8(p.readAll()).right(2000));
        return false;
    }
    // Ответ модели на сообщения; пусто — ошибка
    QString chat(const QString &system, const QString &user)
    {
        QJsonObject req{{QStringLiteral("messages"),
                         QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), system}},
                                    QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), user}}}},
                        {QStringLiteral("temperature"), 0.2},
                        {QStringLiteral("max_tokens"), 1500},
                        {QStringLiteral("stream"), false}};
        QByteArray body;
        if (http(QStringLiteral("/v1/chat/completions"), QJsonDocument(req).toJson(QJsonDocument::Compact), &body, 300000) != 200)
            return {};
        return QJsonDocument::fromJson(body)
            .object()
            .value(QStringLiteral("choices"))
            .toArray()
            .at(0)
            .toObject()
            .value(QStringLiteral("message"))
            .toObject()
            .value(QStringLiteral("content"))
            .toString();
    }

private:
    int http(const QString &path, const QByteArray &post, QByteArray *out, int timeout)
    {
        QNetworkAccessManager net;
        QNetworkRequest req{QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port).arg(path))};
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setTransferTimeout(timeout);
        QNetworkReply *r = post.isEmpty() ? net.get(req) : net.post(req, post);
        QEventLoop loop;
        QObject::connect(r, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QTimer cancelCheck;
        QObject::connect(&cancelCheck, &QTimer::timeout, &loop, [&] {
            if (c.cancelled())
                r->abort();
        });
        cancelCheck.start(500);
        loop.exec();
        *out = r->readAll();
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        r->deleteLater();
        return code;
    }
    const Ctx &c;
    QProcess p;
    int port = 0;
};

bool translate(const Ctx &c, const QList<Segment> &segs, const QString &src, const QString &lang, QStringList &out)
{
    const QString file = c.path(QStringLiteral("translation_%1.json").arg(lang));
    QJsonArray done = readJson(file).array();
    out.clear();
    for (int i = 0; i < segs.size(); ++i)
        out << (i < done.size() && !done.at(i).isNull() ? done.at(i).toString() : QString());
    int first = 0;
    while (first < segs.size() && first < done.size() && !done.at(first).isNull())
        ++first;
    if (first >= segs.size())
        return true;
    Llm llm(c);
    c.report(Translate, 0, T("загрузка модели перевода…"));
    if (!llm.start())
        return false;
    const QString target = lang == QLatin1String("kk") ? QStringLiteral("Kazakh") : QStringLiteral("Russian");
    const QString system =
        QStringLiteral("You are a professional voice-over translator for adult films. Translate spoken dialogue lines from %1 into %2. "
                       "Keep the casual spoken style, slang and explicit words exactly as meant — do not censor, soften, explain or add "
                       "anything. Each translation must be short enough to be spoken in about the same time as the original. "
                       "Reply ONLY with the numbered lines in the form `N| translation`, one per input line, nothing else.")
            .arg(langName(src), target);
    const int batch = 10;
    static const QRegularExpression lineRe(QStringLiteral("^\\s*(\\d+)\\s*[|.):]\\s*(.*)$"));
    for (int i = first; i < segs.size(); i += batch) {
        if (c.cancelled())
            return false;
        const int n = qMin(batch, int(segs.size()) - i);
        QString user;
        // Контекст: предыдущие реплики с уже готовым переводом
        if (i > 0) {
            user += QStringLiteral("Previous lines for context (do not translate again):\n");
            for (int k = qMax(0, i - 4); k < i; ++k)
                user += QStringLiteral("- %1 => %2\n").arg(segs[k].text, out[k]);
            user += QLatin1Char('\n');
        }
        user += QStringLiteral("Translate these lines:\n");
        for (int k = 0; k < n; ++k)
            user += QStringLiteral("%1| %2\n").arg(k + 1).arg(segs[i + k].text);
        QString reply = llm.chat(system, user);
        QHash<int, QString> got;
        for (const QString &l : reply.split(QLatin1Char('\n'))) {
            const auto m = lineRe.match(l);
            if (m.hasMatch())
                got.insert(m.captured(1).toInt(), m.captured(2).trimmed());
        }
        for (int k = 0; k < n; ++k) {
            QString t = got.value(k + 1);
            if (t.isEmpty()) {   // строка пропала — переводим её отдельно
                const QString one = llm.chat(system, QStringLiteral("Translate this line:\n1| %1\n").arg(segs[i + k].text));
                const auto m = lineRe.match(one.split(QLatin1Char('\n')).value(0));
                t = m.hasMatch() ? m.captured(2).trimmed() : QString();
            }
            static const QRegularExpression refuse(QStringLiteral("(I can't|I cannot|I'm sorry|не могу|извините)"), QRegularExpression::CaseInsensitiveOption);
            if (refuse.match(t).hasMatch())
                t.clear();
            out[i + k] = t;   // пусто — фраза не озвучивается
        }
        QJsonArray arr;
        for (int k = 0; k < segs.size(); ++k)
            arr.append(k < i + n ? QJsonValue(out[k]) : QJsonValue());
        writeJson(file, QJsonDocument(arr));
        c.report(Translate, (i + n) * 100 / segs.size(), T("%1 из %2 фраз").arg(i + n).arg(segs.size()));
    }
    return true;
}

// ------------------------------------------------------------------ озвучка (Piper)

// Пол говорящего по высоте голоса (основной тон) в исходной речи: 0 — мужчина, 1 — женщина.
// Короткие и неясные реплики берут пол соседних (один и тот же человек в диалоге).
QVector<int> detectGenders(const Ctx &c, const QString &speechWav, const QList<Segment> &segs)
{
    const QString cache = c.path(QStringLiteral("genders.json"));
    QVector<int> out(segs.size(), -1);
    const QJsonArray saved = readJson(cache).array();
    if (saved.size() == segs.size()) {
        for (int i = 0; i < segs.size(); ++i)
            out[i] = saved.at(i).toInt();
        return out;
    }
    QFile f(speechWav);
    if (!f.open(QIODevice::ReadOnly))
        return QVector<int>(segs.size(), 0);
    // Начало данных в WAV (16 кГц, моно, 16 бит)
    const QByteArray head = f.read(4096);
    qint64 dataPos = -1;
    for (int p = 12; p + 8 <= head.size();) {
        const quint32 len = quint32(uchar(head[p + 4])) | (quint32(uchar(head[p + 5])) << 8) | (quint32(uchar(head[p + 6])) << 16) |
                            (quint32(uchar(head[p + 7])) << 24);
        if (head.mid(p, 4) == "data") {
            dataPos = p + 8;
            break;
        }
        if (len > 1u << 20)
            break;
        p += 8 + int(len) + int(len & 1);
    }
    if (dataPos < 0)
        return QVector<int>(segs.size(), 0);
    constexpr int sr = 16000, frame = 640, hop = 320, minLag = sr / 400, maxLag = sr / 70;
    QVector<double> pitch(segs.size(), 0);
    for (int i = 0; i < segs.size(); ++i) {
        if (i % 20 == 0)
            c.report(Recognize, 100, T("определение голосов…") + QStringLiteral(" %1%").arg(i * 100 / qMax(1, int(segs.size()))));
        const qint64 a = qint64(segs[i].start * sr), b = qint64(segs[i].end * sr);
        if (b - a < frame * 2 || !f.seek(dataPos + a * 2))
            continue;
        const QByteArray raw = f.read(qMin<qint64>(b - a, sr * 20) * 2);
        const int n = raw.size() / 2;
        const auto *s = reinterpret_cast<const qint16 *>(raw.constData());
        // Порог громкости: тихие кадры (паузы, дыхание) пропускаем
        double peak = 0;
        for (int k = 0; k < n; ++k)
            peak = qMax(peak, std::abs(double(s[k])));
        QVector<double> f0;
        for (int pos = 0; pos + frame + maxLag < n; pos += hop) {
            double energy = 0;
            for (int k = 0; k < frame; ++k)
                energy += double(s[pos + k]) * s[pos + k];
            const double rms = std::sqrt(energy / frame);
            if (rms < peak * 0.12 || rms < 200)
                continue;
            // Нормированная автокорреляция: лучший сдвиг = период основного тона
            double corr[maxLag + 1] = {};
            double best = 0;
            int bestLag = 0;
            for (int lag = minLag; lag <= maxLag; ++lag) {
                double xy = 0, yy = 0;
                for (int k = 0; k < frame; k += 2) {
                    xy += double(s[pos + k]) * s[pos + k + lag];
                    yy += double(s[pos + k + lag]) * s[pos + k + lag];
                }
                corr[lag] = xy / std::sqrt(qMax(1.0, energy / 2 * yy));
                if (corr[lag] > best) {
                    best = corr[lag];
                    bestLag = lag;
                }
            }
            // Против ошибки «на октаву ниже»: берём самый короткий период с почти той же корреляцией
            for (int lag = minLag + 1; lag < bestLag; ++lag)
                if (corr[lag] >= best * 0.9 && corr[lag] >= corr[lag - 1] && corr[lag] >= corr[lag + 1]) {
                    bestLag = lag;
                    break;
                }
            if (best > 0.5 && bestLag > 0)
                f0 << double(sr) / bestLag;
        }
        if (f0.size() >= 6) {
            std::sort(f0.begin(), f0.end());
            pitch[i] = f0[f0.size() / 2];   // медиана — устойчиво к срывам
        }
    }
    // Порог: ниже 160 Гц — мужской, выше 175 Гц — женский, между — по соседям
    for (int i = 0; i < segs.size(); ++i)
        out[i] = pitch[i] <= 0 ? -1 : pitch[i] < 160 ? 0 : pitch[i] > 175 ? 1 : -1;
    auto neighbour = [&](int i) {
        for (int d = 1; d < 6; ++d) {
            if (i - d >= 0 && out[i - d] >= 0 && segs[i].start - segs[i - d].end < 4)
                return out[i - d];
            if (i + d < out.size() && out[i + d] >= 0 && segs[i + d].start - segs[i].end < 4)
                return out[i + d];
        }
        return -1;
    };
    for (int i = 0; i < segs.size(); ++i)
        if (out[i] < 0)
            out[i] = neighbour(i);
    // Одиночная «выскочившая» реплика с пограничной высотой — как у соседей, если они согласны
    for (int i = 1; i + 1 < segs.size(); ++i)
        if (out[i - 1] >= 0 && out[i - 1] == out[i + 1] && out[i] != out[i - 1] && pitch[i] > 140 && pitch[i] < 195)
            out[i] = out[i - 1];
    QJsonArray arr;
    int men = 0, women = 0;
    for (int &g : out) {
        if (g < 0)
            g = 0;
        arr.append(g);
        (g ? women : men) += 1;
    }
    writeJson(cache, QJsonDocument(arr));
    c.log(QStringLiteral("голоса: мужских реплик %1, женских %2").arg(men).arg(women));
    return out;
}

// Настройки голоса для Piper 2023 года: в новых .json голосов есть фонемы из нескольких символов («aɪ»),
// старый Piper на них падает. Такие записи ему не нужны (он делит фонемы по символам) — убираем в копии.
QString piperConfig(const Ctx &c, const QString &json)
{
    QFile f(json);
    if (!f.open(QIODevice::ReadOnly))
        return json;
    QJsonObject cfg = QJsonDocument::fromJson(f.readAll()).object();
    QJsonObject map = cfg.value(QStringLiteral("phoneme_id_map")).toObject();
    int removed = 0;
    for (const QString &key : map.keys())
        if (key.toUcs4().size() != 1) {
            map.remove(key);
            ++removed;
        }
    if (!removed)
        return json;
    cfg.insert(QStringLiteral("phoneme_id_map"), map);
    const QString fixed = c.path(QStringLiteral("piper_") + QFileInfo(json).fileName());
    writeJson(fixed, QJsonDocument(cfg));
    c.log(QStringLiteral("голос %1: убрано составных фонем %2").arg(QFileInfo(json).fileName()).arg(removed));
    return fixed;
}

bool speak(const Ctx &c, const QStringList &lines, const QString &lang, const QString &outDir, const QVector<int> &genders)
{
    QDir().mkpath(outDir);
    const QStringList voices = voicesFor(c.s, lang);   // [мужской, женский] или один
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifndef Q_OS_WIN
    env.insert(QStringLiteral("LD_LIBRARY_PATH"), QFileInfo(piper()).absolutePath() + QLatin1Char(':') + env.value(QStringLiteral("LD_LIBRARY_PATH")));
#endif
    // Сколько всего озвучить (для общего хода по обоим голосам)
    int todo = 0, made = 0;
    for (int i = 0; i < lines.size(); ++i)
        if (!lines[i].trimmed().isEmpty() && QFileInfo(QStringLiteral("%1/%2.wav").arg(outDir).arg(i, 5, 10, QLatin1Char('0'))).size() <= 100)
            ++todo;
    if (!todo)
        return true;
    for (int v = 0; v < voices.size(); ++v) {
        const ModelFile voice = piperVoice(lang, voices[v]);
        QByteArray input;
        QList<QByteArray> each;   // по строке на фразу — на случай, если Piper споткнётся на одной из них
        for (int i = 0; i < lines.size(); ++i) {
            const int g = voices.size() > 1 ? genders.value(i, 0) : 0;
            if (g != v)
                continue;
            const QString wav = QStringLiteral("%1/%2.wav").arg(outDir).arg(i, 5, 10, QLatin1Char('0'));
            if (lines[i].trimmed().isEmpty() || QFileInfo(wav).size() > 100)
                continue;
            const QByteArray line =
                QJsonDocument(QJsonObject{{QStringLiteral("text"), lines[i]}, {QStringLiteral("output_file"), WinPath::forTool(wav)}})
                    .toJson(QJsonDocument::Compact) +
                '\n';
            input += line;
            each << line;
        }
        if (input.isEmpty())
            continue;
        // Модель и её .json — явно: короткое имя файла (8.3) не даст Piper найти .json рядом самому
        QStringList args{QStringLiteral("--model"), WinPath::forTool(voice.path), QStringLiteral("--config"), WinPath::forTool(piperConfig(c, voice.path + QStringLiteral(".json"))),
                         QStringLiteral("--json-input"), QStringLiteral("--length_scale"),
                         QString::number(1.0 / qBound(0.5, c.s.speed, 2.0), 'f', 2), QStringLiteral("--sentence_silence"),
                         QStringLiteral("0.1")};
        const QString espeak = QFileInfo(piper()).absolutePath() + QStringLiteral("/espeak-ng-data");
        if (QFileInfo(espeak).isDir())
            args << QStringLiteral("--espeak_data") << WinPath::forTool(espeak);
        const auto onLine = [&](const QString &l) {
            if (l.contains(QLatin1String(".wav"))) {
                ++made;
                c.report(Speak, qMin(100, made * 100 / todo), T("%1 из %2 фраз").arg(made).arg(todo));
            }
        };
        if (run(c, piper(), args, onLine, nullptr, input, env))
            continue;
        if (c.cancelled())
            return false;
        // Пачка оборвалась — озвучиваем оставшиеся фразы по одной, неозвучиваемые пропускаем
        c.log(QStringLiteral("Piper оборвался — озвучка по одной фразе"));
        int good = 0, skipped = 0;
        for (const QByteArray &line : each) {
            const QString wav = QJsonDocument::fromJson(line).object().value(QStringLiteral("output_file")).toString();
            if (QFileInfo(wav).size() > 100) {
                ++good;
                continue;
            }
            if (run(c, piper(), args, onLine, nullptr, line, env))
                ++good;
            else if (c.cancelled())
                return false;
            else {
                ++skipped;
                c.log(QStringLiteral("пропущена фраза: ") + QString::fromUtf8(line).trimmed());
            }
        }
        if (!good)
            return false;
        if (skipped)
            c.log(QStringLiteral("не озвучено фраз: %1").arg(skipped));
    }
    return true;
}

// ------------------------------------------------------------------ сведение

struct Wav {
    int rate = 0, channels = 0;
    QByteArray pcm;   // 16 бит
};
Wav readWav(const QString &path)
{
    Wav w;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return w;
    const QByteArray b = f.readAll();
    if (b.size() < 44 || !b.startsWith("RIFF"))
        return w;
    int pos = 12;
    int bits = 0;
    while (pos + 8 <= b.size()) {
        const QByteArray id = b.mid(pos, 4);
        const quint32 len = quint32(uchar(b[pos + 4])) | (quint32(uchar(b[pos + 5])) << 8) | (quint32(uchar(b[pos + 6])) << 16) |
                            (quint32(uchar(b[pos + 7])) << 24);
        if (id == "fmt ") {
            w.channels = uchar(b[pos + 10]) | (uchar(b[pos + 11]) << 8);
            w.rate = int(quint32(uchar(b[pos + 12])) | (quint32(uchar(b[pos + 13])) << 8) | (quint32(uchar(b[pos + 14])) << 16));
            bits = uchar(b[pos + 22]);
        } else if (id == "data") {
            w.pcm = b.mid(pos + 8, int(qMin<quint32>(len, quint32(b.size() - pos - 8))));
            break;
        }
        pos += 8 + int(len) + (len & 1);
    }
    if (bits != 16)
        w.pcm.clear();
    return w;
}
void wavHeader(QIODevice &f, int rate, int channels, int bits, int format, quint32 dataBytes)
{
    auto u32 = [&](quint32 v) { const char d[4] = {char(v), char(v >> 8), char(v >> 16), char(v >> 24)}; f.write(d, 4); };
    auto u16 = [&](quint16 v) { const char d[2] = {char(v), char(v >> 8)}; f.write(d, 2); };
    f.write("RIFF");
    u32(36 + dataBytes);
    f.write("WAVEfmt ");
    u32(16);
    u16(quint16(format));
    u16(quint16(channels));
    u32(quint32(rate));
    u32(quint32(rate * channels * bits / 8));
    u16(quint16(channels * bits / 8));
    u16(quint16(bits));
    f.write("data");
    u32(dataBytes);
}

constexpr int kRate = 24000;   // дорожка голоса
constexpr int kEnvRate = 1000; // огибающая приглушения

// Голос перевода на всю длину фильма + огибающая приглушения оригинала
bool buildVoice(const Ctx &c, const QList<Segment> &segs, const QStringList &lines, const QString &ttsDir, double duration,
                const QString &voiceWav, const QString &envWav, QString &srt)
{
    const qint64 total = qint64(duration * kRate);
    QFile v(voiceWav);
    if (!v.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    wavHeader(v, kRate, 1, 16, 1, quint32(total * 2));
    qint64 cursor = 0;
    QList<QPair<double, double>> spoken;
    int srtN = 0;
    auto fmt = [](double t) {
        const qint64 ms = qint64(t * 1000);
        return QStringLiteral("%1:%2:%3,%4").arg(ms / 3600000, 2, 10, QLatin1Char('0')).arg(ms / 60000 % 60, 2, 10, QLatin1Char('0'))
            .arg(ms / 1000 % 60, 2, 10, QLatin1Char('0')).arg(ms % 1000, 3, 10, QLatin1Char('0'));
    };
    QByteArray silence(kRate * 2, '\0');
    auto pad = [&](qint64 upto) {
        while (cursor < upto) {
            const qint64 n = qMin<qint64>(upto - cursor, kRate);
            v.write(silence.constData(), n * 2);
            cursor += n;
        }
    };
    for (int i = 0; i < segs.size(); ++i) {
        if (c.cancelled())
            return false;
        c.report(Mix, i * 70 / qMax(1, int(segs.size())));
        const QString wav = QStringLiteral("%1/%2.wav").arg(ttsDir).arg(i, 5, 10, QLatin1Char('0'));
        if (lines.value(i).trimmed().isEmpty() || !QFileInfo::exists(wav))
            continue;
        // Сколько места у фразы: до начала следующей (не больше конца фразы + 0,8 с)
        double slot = segs[i].end - segs[i].start + 0.8;
        for (int k = i + 1; k < segs.size(); ++k)
            if (!lines.value(k).trimmed().isEmpty()) {
                slot = qMin(slot, segs[k].start - segs[i].start);
                break;
            }
        slot = qMax(0.4, slot);
        Wav w = readWav(wav);
        if (w.pcm.isEmpty())
            continue;
        const double dur = double(w.pcm.size()) / 2 / qMax(1, w.channels) / qMax(1, w.rate);
        const double tempo = qBound(1.0, dur / slot, 1.3);   // длиннее места — ускорить до 1,3×
        if (w.rate != kRate || w.channels != 1 || tempo > 1.01) {
            const QString fixed = wav + QStringLiteral(".fit.wav");
            QProcess p;
            p.start(Tools::ffmpeg(), {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-i"), wav,
                                      QStringLiteral("-af"), QStringLiteral("atempo=%1").arg(tempo, 0, 'f', 3), QStringLiteral("-ar"),
                                      QString::number(kRate), QStringLiteral("-ac"), QStringLiteral("1"), QStringLiteral("-c:a"),
                                      QStringLiteral("pcm_s16le"), fixed});
            p.waitForFinished(60000);
            w = readWav(fixed);
            QFile::remove(fixed);
            if (w.pcm.isEmpty())
                continue;
        }
        qint64 at = qint64(segs[i].start * kRate);
        if (at < cursor)
            at = cursor;   // предыдущая фраза ещё звучит — сразу за ней
        if (at >= total)
            break;
        pad(at);
        const qint64 n = qMin<qint64>(w.pcm.size() / 2, total - cursor);
        v.write(w.pcm.constData(), n * 2);
        const double a = double(cursor) / kRate;
        cursor += n;
        const double b = double(cursor) / kRate;
        spoken.append({a, b});
        srt += QStringLiteral("%1\n%2 --> %3\n%4\n\n").arg(++srtN).arg(fmt(a), fmt(b), lines[i].trimmed());
    }
    pad(total);
    v.close();

    // Огибающая: 1 вне речи перевода, 10^(-дБ/20) под ней, плавно (100 мс на спад, 250 мс на подъём)
    const double low = std::pow(10.0, -c.s.duckDb / 20.0);
    const qint64 en = qint64(duration * kEnvRate) + 1;
    QFile e(envWav);
    if (!e.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    wavHeader(e, kEnvRate, 1, 32, 3, quint32(en * 4));
    int k = 0;
    QByteArray buf;
    buf.reserve(int(qMin<qint64>(en, 1 << 20)) * 4);
    for (qint64 i = 0; i < en; ++i) {
        const double t = double(i) / kEnvRate;
        while (k < spoken.size() && spoken[k].second + 0.25 < t)
            ++k;
        double w = 0;
        for (int j = k; j < spoken.size() && spoken[j].first - 0.1 <= t; ++j) {
            const double a = spoken[j].first, b = spoken[j].second;
            double x = 0;
            if (t >= a && t <= b)
                x = 1;
            else if (t < a)
                x = (t - (a - 0.1)) / 0.1;
            else
                x = 1 - (t - b) / 0.25;
            w = qMax(w, qBound(0.0, x, 1.0));
        }
        const float g = float(1.0 - (1.0 - low) * w);
        buf.append(reinterpret_cast<const char *>(&g), 4);
        if (buf.size() >= (1 << 20)) {
            e.write(buf);
            buf.clear();
        }
    }
    e.write(buf);
    e.close();
    return true;
}

} // namespace

// ------------------------------------------------------------------ дорожки ИИ в файле

QStringList aiTracks(const QString &file)
{
    QStringList out;
    for (const Track &t : tracks(probe(file), QStringLiteral("audio")))
        if (t.title.contains(QLatin1String("(ИИ)")))
            out << t.title;
    return out;
}

// ------------------------------------------------------------------ весь конвейер

bool process(const QString &file, const Settings &s, const Hooks &hooks, QString *note)
{
    Ctx c{file, workDir(file), s, hooks};
    auto fail = [&](const QString &why) {
        c.log(QStringLiteral("ОШИБКА: ") + why);
        if (note)
            *note = why;
        return false;
    };
    c.log(QStringLiteral("=== %1").arg(file));
    QString why;
    if (!toolsReady(&why))
        return fail(T("не найдены модули: %1").arg(why));
    if (!missingModels(s).isEmpty())
        return fail(T("не скачаны модели ИИ-озвучки"));

    const QJsonObject info = probe(file);
    const double duration = info.value(QStringLiteral("format")).toObject().value(QStringLiteral("duration")).toString().toDouble();
    const QList<Track> audio = tracks(info, QStringLiteral("audio"));
    if (audio.isEmpty() || duration <= 0)
        return fail(T("в файле нет звука"));

    // Какие языки делать
    QStringList langs;
    QList<int> replace;   // номера дорожек ИИ, которые заменяем
    for (const QString &lang : s.langs) {
        bool haveAi = false, haveReal = false;
        for (const Track &t : audio) {
            if (t.title == aiTitle(lang)) {
                haveAi = true;
                if (s.replaceExisting)
                    replace << t.index;
            } else if (t.lang == iso3(lang) && !t.title.contains(QLatin1String("ИИ")))
                haveReal = true;
        }
        if (haveAi && !s.replaceExisting) {
            c.log(QStringLiteral("уже есть %1 — пропуск").arg(aiTitle(lang)));
            continue;
        }
        if (lang == QLatin1String("ru") && haveReal && s.skipRealRussian) {
            c.log(QStringLiteral("есть русская дорожка — пропуск"));
            continue;
        }
        langs << lang;
    }
    if (langs.isEmpty()) {
        if (note)
            *note = T("дорожка уже есть — пропущено");
        return true;
    }
    // Исходный звук: дорожка по умолчанию, не ИИ
    int src = 0;
    for (const Track &t : audio)
        if (!t.title.contains(QLatin1String("ИИ")) && t.isDefault) {
            src = t.index;
            break;
        }

    // 1. Звук для распознавания
    const QString speech = c.path(QStringLiteral("speech.wav"));
    if (!QFileInfo::exists(speech)) {
        c.report(Audio, 0);
        const QString tmp = speech + QStringLiteral(".tmp.wav");
        QStringList args{QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-progress"), QStringLiteral("pipe:1"),
                         QStringLiteral("-i"), file, QStringLiteral("-map"), QStringLiteral("0:a:%1").arg(src), QStringLiteral("-ac"),
                         QStringLiteral("1"), QStringLiteral("-ar"), QStringLiteral("16000"), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"), tmp};
        if (!run(c, Tools::ffmpeg(), args, [&](const QString &l) {
                if (l.startsWith(QLatin1String("out_time_ms=")))
                    c.report(Audio, int(l.mid(12).toDouble() / 1e6 * 100 / duration));
            }))
            return c.cancelled() ? false : fail(T("не удалось извлечь звук"));
        QFile::rename(tmp, speech);
    }
    c.report(Audio, 100);
    if (c.cancelled())
        return false;

    // 2. Распознавание
    QList<Segment> segs;
    QString srcLang;
    c.report(Recognize, 0);
    if (!recognize(c, speech, segs, srcLang))
        return c.cancelled() ? false : fail(T("распознавание не удалось — подробности в журнале"));
    c.report(Recognize, 100, T("%1 фраз, язык: %2").arg(segs.size()).arg(srcLang));
    if (segs.isEmpty()) {
        if (note)
            *note = T("речь не найдена — озвучивать нечего");
        return true;
    }

    // Пол говорящих — по исходной речи (нужен, если голос «автоматически»)
    bool autoVoice = false;
    for (const QString &lang : langs)
        autoVoice |= voicesFor(s, lang).size() > 1;
    const QVector<int> genders = autoVoice ? detectGenders(c, speech, segs) : QVector<int>(segs.size(), 0);
    if (c.cancelled())
        return false;

    QList<QPair<QString, QString>> dubs;   // язык → готовый звук
    QString srtRu;
    for (const QString &lang : langs) {
        if (srcLang == lang) {
            c.log(QStringLiteral("фильм уже на языке %1 — пропуск").arg(lang));
            continue;
        }
        // 3. Перевод
        QStringList lines;
        c.report(Translate, 0);
        if (!translate(c, segs, srcLang, lang, lines))
            return c.cancelled() ? false : fail(T("перевод не удался — подробности в журнале"));
        // 4. Озвучка
        const QString tts = c.path(QStringLiteral("tts_%1").arg(lang));
        c.report(Speak, 0);
        if (!speak(c, lines, lang, tts, genders))
            return c.cancelled() ? false : fail(T("озвучка не удалась — подробности в журнале"));
        // 5. Сведение
        const QString dub = c.path(QStringLiteral("dub_%1.m4a").arg(lang));
        if (!QFileInfo::exists(dub)) {
            c.report(Mix, 0);
            const QString voice = c.path(QStringLiteral("voice_%1.wav").arg(lang)), env = c.path(QStringLiteral("env_%1.wav").arg(lang));
            QString srt;
            if (!buildVoice(c, segs, lines, tts, duration, voice, env, srt))
                return c.cancelled() ? false : fail(T("сведение не удалось"));
            QFile sf(c.path(QStringLiteral("subs_%1.srt").arg(lang)));
            if (sf.open(QIODevice::WriteOnly | QIODevice::Truncate))
                sf.write(srt.toUtf8());
            sf.close();
            const QString graph =
                QStringLiteral("[0:a:%1]aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo[o];"
                               "[2:a]aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo[e];[o][e]amultiply[d];"
                               "[1:a]aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo,volume=1.5[v];"
                               "[d][v]amix=inputs=2:duration=first:normalize=0,alimiter=limit=0.97[out]")
                    .arg(src);
            const QString tmp = dub + QStringLiteral(".tmp.m4a");
            if (!run(c, Tools::ffmpeg(),
                     {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-progress"), QStringLiteral("pipe:1"),
                      QStringLiteral("-i"), file, QStringLiteral("-i"), voice, QStringLiteral("-i"), env, QStringLiteral("-filter_complex"),
                      graph, QStringLiteral("-map"), QStringLiteral("[out]"), QStringLiteral("-t"), QString::number(duration, 'f', 3),
                      QStringLiteral("-c:a"), QStringLiteral("aac"), QStringLiteral("-b:a"), QStringLiteral("192k"), tmp},
                     [&](const QString &l) {
                         if (l.startsWith(QLatin1String("out_time_ms=")))
                             c.report(Mix, 70 + int(l.mid(12).toDouble() / 1e6 * 30 / duration));
                     }))
                return c.cancelled() ? false : fail(T("сведение не удалось — подробности в журнале"));
            QFile::rename(tmp, dub);
            QFile::remove(voice);
            QFile::remove(env);
        }
        dubs.append({lang, dub});
        if (lang == QLatin1String("ru"))
            srtRu = c.path(QStringLiteral("subs_ru.srt"));
    }
    if (dubs.isEmpty()) {
        if (note)
            *note = T("фильм уже на нужном языке — пропущено");
        return true;
    }

    // 6. Вшивание: видео и все дорожки копируются как есть, добавляются новые
    c.report(Embed, 0);
    const QFileInfo fi(file);
    const bool mkv = fi.suffix().compare(QLatin1String("mkv"), Qt::CaseInsensitive) == 0;
    const QString target = mkv ? file : fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".mkv"));
    const QString tmp = fi.dir().filePath(QStringLiteral(".") + fi.completeBaseName() + QStringLiteral(".aidub.tmp.mkv"));
    QStringList args{QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-i"), file};
    for (const auto &d : dubs)
        args << QStringLiteral("-i") << d.second;
    const bool subs = s.subtitles && !srtRu.isEmpty() && QFileInfo(srtRu).size() > 0;
    if (subs)
        args << QStringLiteral("-i") << srtRu;
    args << QStringLiteral("-map") << QStringLiteral("0");
    for (int r : replace)
        args << QStringLiteral("-map") << QStringLiteral("-0:a:%1").arg(r);
    // Старые субтитры ИИ — тоже заменить
    const QList<Track> subTracks = tracks(info, QStringLiteral("subtitle"));
    int removedSubs = 0;
    if (subs)
        for (const Track &t : subTracks)
            if (t.title == aiTitle(QStringLiteral("ru"))) {
                args << QStringLiteral("-map") << QStringLiteral("-0:s:%1").arg(t.index);
                ++removedSubs;
            }
    for (int k = 0; k < dubs.size(); ++k)
        args << QStringLiteral("-map") << QStringLiteral("%1:a").arg(k + 1);
    if (subs)
        args << QStringLiteral("-map") << QStringLiteral("%1:s").arg(dubs.size() + 1);
    args << QStringLiteral("-c") << QStringLiteral("copy") << QStringLiteral("-map_metadata") << QStringLiteral("0")
         << QStringLiteral("-map_chapters") << QStringLiteral("0");
    const int keptAudio = int(audio.size()) - int(replace.size());
    if (s.makeDefault)
        args << QStringLiteral("-disposition:a") << QStringLiteral("0");
    for (int k = 0; k < dubs.size(); ++k) {
        const int idx = keptAudio + k;
        args << QStringLiteral("-metadata:s:a:%1").arg(idx) << QStringLiteral("title=%1").arg(aiTitle(dubs[k].first))
             << QStringLiteral("-metadata:s:a:%1").arg(idx) << QStringLiteral("language=%1").arg(iso3(dubs[k].first))
             << QStringLiteral("-disposition:a:%1").arg(idx) << (s.makeDefault && k == 0 ? QStringLiteral("default") : QStringLiteral("0"));
    }
    if (s.makeDefault) {   // флаг «по умолчанию» был у оригинала — оставить только у перевода
    } else {
        for (const Track &t : audio)
            if (t.isDefault && !replace.contains(t.index)) {
                int idx = t.index;
                for (int r : replace)
                    idx -= r < t.index ? 1 : 0;
                args << QStringLiteral("-disposition:a:%1").arg(idx) << QStringLiteral("default");
            }
    }
    if (subs) {
        const int idx = int(subTracks.size()) - removedSubs;
        args << QStringLiteral("-metadata:s:s:%1").arg(idx) << QStringLiteral("title=%1").arg(aiTitle(QStringLiteral("ru")))
             << QStringLiteral("-metadata:s:s:%1").arg(idx) << QStringLiteral("language=rus") << QStringLiteral("-disposition:s:%1").arg(idx)
             << QStringLiteral("0");
    }
    args << QStringLiteral("-f") << QStringLiteral("matroska") << tmp;
    if (!run(c, Tools::ffmpeg(), args)) {
        QFile::remove(tmp);
        return c.cancelled() ? false : fail(T("не удалось вшить дорожку — подробности в журнале"));
    }
    // Проверка: длительность, главы и число дорожек
    const QJsonObject after = probe(tmp);
    const double d2 = after.value(QStringLiteral("format")).toObject().value(QStringLiteral("duration")).toString().toDouble();
    const int ch1 = info.value(QStringLiteral("chapters")).toArray().size(), ch2 = after.value(QStringLiteral("chapters")).toArray().size();
    const int a2 = tracks(after, QStringLiteral("audio")).size();
    if (qAbs(d2 - duration) > 2.0 || ch1 != ch2 || a2 != keptAudio + dubs.size()) {
        QFile::remove(tmp);
        return fail(T("проверка нового файла не прошла (длительность %1/%2, главы %3/%4) — исходный файл не тронут")
                        .arg(d2, 0, 'f', 1).arg(duration, 0, 'f', 1).arg(ch2).arg(ch1));
    }
    // Замена: исходный файл — в .bak (если просили) или удаляется после успешной подмены
    if (mkv) {
        const QString old = file + (s.backup ? QStringLiteral(".bak") : QStringLiteral(".aidub-old"));
        QFile::remove(old);
        if (!QFile::rename(file, old)) {
            QFile::remove(tmp);
            return fail(T("файл занят другой программой — закройте плеер и повторите"));
        }
        if (!QFile::rename(tmp, target)) {
            QFile::rename(old, file);
            QFile::remove(tmp);
            return fail(T("не удалось заменить файл"));
        }
        if (!s.backup)
            QFile::remove(old);
    } else {
        QFile::remove(target);
        if (!QFile::rename(tmp, target))
            return fail(T("не удалось сохранить %1").arg(target));
    }
    // Субтитры рядом с фильмом (.ru.srt) — для плееров и ручной правки
    if (s.subtitles && !srtRu.isEmpty()) {
        const QString side = QFileInfo(target).dir().filePath(QFileInfo(target).completeBaseName() + QStringLiteral(".ru.srt"));
        QFile::remove(side);
        QFile::copy(srtRu, side);
    }
    // Тяжёлые промежуточные файлы больше не нужны; текст распознавания и перевода остаётся для правки
    QFile::remove(speech);
    for (const auto &d : dubs) {
        QDir(c.path(QStringLiteral("tts_%1").arg(d.first))).removeRecursively();
        QFile::remove(d.second);
    }
    c.report(Embed, 100);
    QStringList names;
    for (const auto &d : dubs)
        names << aiTitle(d.first);
    c.log(QStringLiteral("готово: ") + names.join(QStringLiteral(", ")));
    if (note)
        *note = T("добавлено: %1").arg(names.join(QStringLiteral(", ")));
    return true;
}

} // namespace AiDub
