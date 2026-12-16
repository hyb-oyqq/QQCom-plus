#include "trafficwriter.h"
#include "ui/common/endpointformat.h"
#include <QIODevice>

namespace {
QString field(QString text)
{
    text.replace(QLatin1Char('\t'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    return text;
}

QString portName(const Traffic::Source &source)
{
    return source.endpointIndex < 0 ? QStringLiteral("-") : endpointLabel(source.endpointIndex, source.endpointKind);
}
}

QString TrafficWriter::logBatch(QSpan<const Traffic::Message> messages, PayloadCodec::Format format)
{
    QString block;
    block.reserve(messages.size() * 96);
    for (const auto &r : messages) {
        // 只有事件没有载荷时才用说明作正文。日志和 TSV 的字段都不能引入额外的行或列。
        const auto body = !r.isData() && r.raw.isEmpty() ? field(r.statusText) : PayloadCodec::render(r.raw, format);
        block += r.timestamp.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
            + QLatin1Char('\t') + portName(r.source)
            + QLatin1Char('\t') + (r.source.hasPeer() ? field(r.source.peerAddress) : QStringLiteral("-"))
            + QLatin1Char('\t') + Traffic::directionName(r.direction)
            + QLatin1Char('\t') + body + QLatin1Char('\n');
    }
    return block;
}

bool TrafficWriter::writePreview(QIODevice &output, QSpan<const Traffic::Message> records)
{
    // 不把整份历史再展开成一份可能超过 GB 的 HEX 文本。每批最多超出目标一行。
    constexpr qsizetype ChunkBytes = 64 * 1024;
    QByteArray chunk("# QQCom-plus traffic preview\n"
                     "Time\tPort\tPeer\tDirection\tOrigin\tFraming\tState\tBytes\tTruncated\tHEX\n");
    chunk.reserve(ChunkBytes);
    for (const auto &r : records) {
        chunk += QStringLiteral("%1\t%2\t%3\t%4\t%5\t%6\t%7\t%8\t%9\t")
                     .arg(r.timestamp.toString(Qt::ISODateWithMs), portName(r.source), field(r.source.peerAddress),
                         Traffic::directionName(r.direction), Traffic::originName(r.origin),
                         Traffic::framingName(r.framing), Traffic::stateName(r.state),
                         QString::number(r.displayBytes()), r.truncated ? QStringLiteral("yes") : QStringLiteral("no"))
                     .toUtf8();
        chunk += r.raw.toHex(' ').toUpper();
        chunk += '\n';
        if (chunk.size() < ChunkBytes) continue;
        if (output.write(chunk) != chunk.size()) return false;
        chunk.resize(0);
    }
    return chunk.isEmpty() || output.write(chunk) == chunk.size();
}
