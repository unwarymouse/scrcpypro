#pragma once

// Internal helpers shared by DeviceStore and Settings: read a JSON object file, and write one
// atomically (<file>.tmp, then rename over the target).

#include <QJsonObject>
#include <QString>

namespace sp::jsonfile {

enum class ReadStatus { Ok, Missing, Malformed };

// Missing: the file does not exist. Malformed: unreadable, not JSON, or the root is not an object.
ReadStatus readObject(const QString& path, QJsonObject& out);

// Creates the parent directory when missing. Never leaves <path>.tmp behind.
bool writeObjectAtomic(const QString& path, const QJsonObject& object);

} // namespace sp::jsonfile
