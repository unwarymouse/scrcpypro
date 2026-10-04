#pragma once

// Internal helpers shared by DeviceStore and Settings: read a JSON object file, and write one
// atomically (QSaveFile: the old file stays intact until the new one fully replaces it).

#include <QJsonObject>
#include <QString>

namespace sp::jsonfile {

enum class ReadStatus { Ok, Missing, Malformed };

// Missing: the file does not exist. Malformed: unreadable, not JSON, or the root is not an object.
ReadStatus readObject(const QString& path, QJsonObject& out);

// Creates the parent directory when missing. On failure the existing file is unchanged.
bool writeObjectAtomic(const QString& path, const QJsonObject& object);

} // namespace sp::jsonfile
