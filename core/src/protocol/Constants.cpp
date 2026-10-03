#include "sp/protocol/Constants.h"

namespace sp::proto {

QString codecName(quint32 id)
{
    switch (id) {
    case kCodecH264: return QStringLiteral("h264");
    case kCodecH265: return QStringLiteral("h265");
    case kCodecAV1: return QStringLiteral("av1");
    case kCodecOpus: return QStringLiteral("opus");
    case kCodecAAC: return QStringLiteral("aac");
    case kCodecFlac: return QStringLiteral("flac");
    case kCodecRaw: return QStringLiteral("raw");
    case kCodecDisabled: return QStringLiteral("disabled");
    case kCodecError: return QStringLiteral("error");
    default: return QStringLiteral("unknown(0x%1)").arg(id, 8, 16, QLatin1Char('0'));
    }
}

QString socketName(quint32 scid)
{
    return QStringLiteral("scrcpy_%1").arg(scid, 8, 16, QLatin1Char('0'));
}

} // namespace sp::proto
