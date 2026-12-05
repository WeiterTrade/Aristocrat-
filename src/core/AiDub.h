#pragma once
#include <QString>
#include <QStringList>
#include <functional>

// ИИ-озвучка: русская (и по желанию казахская) закадровая дорожка, вшитая в тот же MKV.
// Всё работает на компьютере, без облаков:
//   звук (ffmpeg) → речь и распознавание (whisper.cpp + Silero VAD) → перевод (llama.cpp, Qwen) →
//   озвучка (Piper) → синхронизация и приглушение оригинала → вшивание дорожки (ffmpeg, без перекодирования видео).
// Каждый этап сохраняет результат в рабочей папке задания — прерванное задание продолжается с того же места.
namespace AiDub {

struct Settings {
    QStringList langs{QStringLiteral("ru")};          // ru, kk
    QString whisper = QStringLiteral("large-v3-turbo"); // small | large-v3-turbo
    QString llm = QStringLiteral("qwen2.5-3b");         // qwen2.5-3b | qwen2.5-7b
    // «auto» — голос по полу говорящего (по высоте голоса в оригинале): мужчины — voiceRuMale, женщины — Ирина
    QString voiceRu = QStringLiteral("auto");           // auto | dmitri | denis | ruslan | irina
    QString voiceRuMale = QStringLiteral("dmitri");     // мужской голос для режима «auto»
    QString voiceKk = QStringLiteral("auto");           // auto (Iseke / Raya) | issai | iseke | raya
    double speed = 1.0;      // темп голоса
    int duckDb = 13;         // насколько приглушать оригинал под переводом, дБ
    bool subtitles = true;   // SRT рядом с фильмом и дорожка субтитров «Русский (ИИ)»
    bool replaceExisting = false;   // дорожка «Русский (ИИ)» уже есть: false — пропустить, true — заменить
    bool skipRealRussian = true;    // есть настоящая русская дорожка — пропустить
    bool makeDefault = false;       // сделать перевод дорожкой по умолчанию
    bool backup = false;            // сохранить копию исходного файла (.bak)
    bool useGpu = true;             // видеокарта для перевода (Vulkan)
    static Settings load();
    void save() const;
};

// Файл модели: скачивается один раз в папку данных программы
struct ModelFile {
    QString title;   // «Распознавание речи (Whisper large-v3-turbo)»
    QString url;
    QString path;    // где лежит на диске
    qint64 size = 0; // примерный размер, байт
};
QString modelsDir();
QList<ModelFile> requiredModels(const Settings &s);
QList<ModelFile> missingModels(const Settings &s);
// Скачать с докачкой (блокирует; вызывать в рабочем потоке). progress(байт скачано, всего)
bool download(const ModelFile &m, const std::function<bool(qint64, qint64)> &progress, QString *error);

// Программы: whisper-cli, llama-server, piper (лежат в tools/ai рядом с программой)
QString whisperCli();
QString llamaServer();
QString piper();
bool toolsReady(QString *why);

enum Stage { Audio = 0, Recognize, Translate, Speak, Mix, Embed, StageCount };
QString stageName(int stage);

struct Hooks {
    std::function<void(int stage, int pct, const QString &text)> progress;
    std::function<bool()> cancelled;   // true — остановиться (результаты этапов сохранены)
};

// Обработать один фильм. Возвращает true при успехе или если делать нечего (note объясняет).
bool process(const QString &file, const Settings &s, const Hooks &hooks, QString *note);

// Уже есть дорожка ИИ? («Русский (ИИ)», «Казахский (ИИ)»)
QStringList aiTracks(const QString &file);

// Рабочая папка задания и его журнал
QString workDir(const QString &file);
QString logFile(const QString &file);

} // namespace AiDub
