#include "JsonFile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>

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

    // QSaveFile writes a temporary file beside the target and commit() replaces the target in one
    // step; on any failure the target is untouched and the temporary file is discarded.
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size())
        return false;   // ~QSaveFile discards the uncommitted temporary file
    return f.commit();
}

} // namespace sp::jsonfile
