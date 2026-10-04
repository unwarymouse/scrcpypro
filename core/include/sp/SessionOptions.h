#pragma once

#include <QJsonObject>

namespace sp {

// placeholder: Task 3 provides the full struct; merge keeps Task 3's version
struct SessionOptions {
    int bitrateMbps = 8;
    int maxSize = 1080;

    QJsonObject toJson() const;
    static SessionOptions fromJson(const QJsonObject& o, const SessionOptions& base);   // sparse
    bool operator==(const SessionOptions&) const = default;
};

} // namespace sp
