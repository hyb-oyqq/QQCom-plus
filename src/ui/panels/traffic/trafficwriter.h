#ifndef TRAFFICWRITER_H
#define TRAFFICWRITER_H

#include "domain/trafficmessage.h"
#include "ui/common/payloadcodec.h"
#include <QSpan>

class QIODevice;

// 日志读取完整到达批次，TSV 读取模型预览。两者都不依赖窗口或文本视图。
namespace TrafficWriter {
QString logBatch(QSpan<const Traffic::Message> messages, PayloadCodec::Format format);
bool writePreview(QIODevice &output, QSpan<const Traffic::Message> records);
}

#endif
