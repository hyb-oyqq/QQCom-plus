#include "trafficmodel.h"
#include <QThreadPool>
#include <utility>

namespace {
constexpr qsizetype PreviewLimit = 4096;
constexpr qsizetype AsyncReleaseRows = 8192;

void applyPreviewLimit(Traffic::Message &record)
{
    if (record.rawLength <= 0) record.rawLength = record.raw.size();
    if (record.raw.size() > PreviewLimit) {
        // 复制有限预览，避免截短长度后仍保留大载荷的分配容量。
        record.raw = QByteArray(record.raw.constData(), PreviewLimit);
        record.truncated = true;
    } else if (record.rawLength > record.raw.size()) {
        record.truncated = true;
    }
}
}

TrafficModel::TrafficModel(QObject *parent) : QObject(parent) {}

int TrafficModel::trimToBudget()
{
    int drop = 0;
    while (drop < m_records.size()
           && (m_rawBytes > m_byteBudget || m_records.size() - drop > m_rowBudget)) {
        m_rawBytes -= m_records.at(drop).raw.size();
        ++drop;
    }
    if (drop > 0) {
        m_records.remove(0, drop);
        m_firstSequence += quint64(drop);
    }
    return drop;
}

void TrafficModel::setBudget(qint64 bytes, int rows)
{
    m_byteBudget = qMax<qint64>(1, bytes);
    m_rowBudget = qMax(1, rows);
    trimToBudget();
}

void TrafficModel::clearHistory(QList<Traffic::Message> pending)
{
    // QList::clear() 会同步析构所有消息并保留容量。换出整个容器，工作线程仅持有旧值，
    // 不捕获模型、窗口或任何文档，清空后立即重收/关窗也不需要等待回调。
    auto records = std::exchange(m_records, {});
    if (records.size() + pending.size() >= AsyncReleaseRows) {
        QThreadPool::globalInstance()->start(
            [records = std::move(records), pending = std::move(pending)]() mutable {
                records = QList<Traffic::Message>();
                pending = QList<Traffic::Message>();
            });
    }
    m_rawBytes = 0;
    m_historyId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_firstSequence = m_nextSequence = 1;
}

void TrafficModel::replaceRecords(QList<Traffic::Message> records)
{
    // 替换入口供示例预览使用，实时数据走 appendRecords。
    if (records.size() > 2000) records = records.last(2000);
    clearHistory();
    appendRecords(std::move(records));
}

int TrafficModel::appendRecords(QList<Traffic::Message> records)
{
    if (records.isEmpty()) return 0;
    // 追加后只改历史自己的副本。增量显示还要使用原批次的完整载荷，先改入参会触发整批分离。
    const auto start = m_records.size();
    m_records.append(std::move(records));
    for (auto i = start; i < m_records.size(); ++i) {
        auto &record = m_records[i];
        applyPreviewLimit(record);
        m_rawBytes += record.raw.size();
    }
    m_nextSequence += quint64(m_records.size() - start);
    return trimToBudget();
}
