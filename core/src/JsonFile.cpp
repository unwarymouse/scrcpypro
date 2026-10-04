#include "JsonFile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>

namespace sp::jsonfile {

ReadStatus readObject(const QString& path, QJsonObject& out)
{
    if (!QFileInfo::exists(path))
        return ReadStatus::Missing;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return ReadStatus::Malformed;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return ReadStatus::Malformed;
    out = doc.object();
    return ReadStatus::Ok;
}

bool writeObjectAtomic(const QString& path, const QJsonObject& object)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;

    const QString tmp = path + QStringLiteral(".tmp");
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    {
        QFile f(tmp);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        const bool written = f.write(bytes) == bytes.size() && f.flush();
        f.close();
        if (!written || f.error() != QFileDevice::NoError) {
            QFile::remove(tmp);
            return false;
        }
    }
    // QFile::rename refuses to overwrite an existing target (always so on Windows): remove it
    // and retry. The target is only gone between those two calls; the data is safe in .tmp.
    if (!QFile::rename(tmp, path)) {
        QFile::remove(path);
        if (!QFile::rename(tmp, path)) {
            QFile::remove(tmp);
            return false;
        }
    }
    return true;
}

} // namespace sp::jsonfile
