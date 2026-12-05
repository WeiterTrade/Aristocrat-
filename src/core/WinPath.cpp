#include "WinPath.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace WinPath {

bool isAscii(const QString &s)
{
    for (const QChar ch : s)
        if (ch.unicode() > 127)
            return false;
    return true;
}

QString asciiRoot()
{
#ifdef Q_OS_WIN
    QString base = QProcessEnvironment::systemEnvironment().value(QStringLiteral("ProgramData"));
    if (base.isEmpty() || !isAscii(base))
        base = QStringLiteral("C:/ProgramData");
    const QString d = QDir::fromNativeSeparators(base) + QStringLiteral("/AristocratAI");
    if (!isAscii(d) || !QDir().mkpath(d))
        return QString();
    return d;
#else
    return QString();
#endif
}

#ifdef Q_OS_WIN
static QString shortName(const QString &existing)
{
    const QString native = QDir::toNativeSeparators(existing);
    const std::wstring in = native.toStdWString();
    const DWORD need = GetShortPathNameW(in.c_str(), nullptr, 0);
    if (need == 0)
        return QString();
    std::wstring out(need, L'\0');
    const DWORD got = GetShortPathNameW(in.c_str(), &out[0], need);
    if (got == 0 || got >= need)
        return QString();
    out.resize(got);
    return QString::fromStdWString(out);
}
#endif

QString forTool(const QString &path)
{
    const QString native = QDir::toNativeSeparators(path);
#ifdef Q_OS_WIN
    if (isAscii(native))
        return native;
    const QFileInfo fi(path);
    if (fi.exists()) {
        const QString s = shortName(fi.absoluteFilePath());
        if (!s.isEmpty() && isAscii(s))
            return s;
    } else if (isAscii(fi.fileName())) {
        const QString s = shortName(fi.absolutePath());
        if (!s.isEmpty() && isAscii(s))
            return s + QLatin1Char('\\') + fi.fileName();
    }
    // Короткие имена отключены — существующий файл кладём в латинскую папку (жёсткая ссылка: мгновенно и без места)
    const QString root = asciiRoot();
    if (fi.isFile() && !root.isEmpty()) {
        const QString dir = root + QStringLiteral("/links");
        QDir().mkpath(dir);
        const QString key = QString::fromLatin1(
            QCryptographicHash::hash(fi.absoluteFilePath().toUtf8(), QCryptographicHash::Sha1).toHex().left(12));
        QString suffix = fi.suffix();
        if (!isAscii(suffix))
            suffix = QStringLiteral("bin");
        const QString link = dir + QLatin1Char('/') + key + QLatin1Char('.') + suffix;
        const QFileInfo li(link);
        if (li.exists() && li.size() == fi.size())
            return QDir::toNativeSeparators(link);
        QFile::remove(link);
        const std::wstring to = QDir::toNativeSeparators(link).toStdWString();
        const std::wstring from = QDir::toNativeSeparators(fi.absoluteFilePath()).toStdWString();
        if (CreateHardLinkW(to.c_str(), from.c_str(), nullptr) || QFile::copy(fi.absoluteFilePath(), link))
            return QDir::toNativeSeparators(link);
    }
#endif
    return native;
}

} // namespace WinPath
