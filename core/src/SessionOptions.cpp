// placeholder: Task 3 provides the full struct; merge keeps Task 3's version
#include "sp/SessionOptions.h"

namespace sp {

QJsonObject SessionOptions::toJson() const
{
    return {{"bitrateMbps", bitrateMbps}, {"maxSize", maxSize}};
}

SessionOptions SessionOptions::fromJson(const QJsonObject& o, const SessionOptions& base)
{
    SessionOptions s = base;
    s.bitrateMbps = o.value("bitrateMbps").toInt(s.bitrateMbps);
    s.maxSize = o.value("maxSize").toInt(s.maxSize);
    return s;
}

} // namespace sp
