#include "packagedownload.h"

#include <QList>
#include <QPair>
#include <QSslSocket>

#include <utility>

namespace {

constexpr int MaxRedirects = 5;
constexpr qsizetype MaxHeadBytes = 64 * 1024;  // 应答头（含状态行）与分块编码的尾部头各自的上限
constexpr qsizetype MaxChunkLineBytes = 4096; // 一行块头（块长加扩展）的上限

const QString MalformedResponse = QStringLiteral("malformed response");
const QString HeadersTooLarge = QStringLiteral("response headers too large");

bool isHttpUrl(const QUrl &url)
{
    return url.isValid() && !url.host().isEmpty()
        && (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http"));
}

// 纯十进制数字，不带符号与空白。
bool parseDecimal(QByteArrayView text, qint64 *value)
{
    if (text.isEmpty() || text.size() > 18) return false;
    qint64 result = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        result = result * 10 + (c - '0');
    }
    *value = result;
    return true;
}

// 纯十六进制数字（块长），不带 "0x"、符号与空白。
bool parseHex(QByteArrayView text, qint64 *value)
{
    if (text.isEmpty() || text.size() > 15) return false;
    qint64 result = 0;
    for (const char c : text) {
        int digit = 0;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return false;
        result = result * 16 + digit;
    }
    *value = result;
    return true;
}

// "bytes <首>-<尾>/<总长>"，要求首 <= 尾 < 总长；总长是 "*" 不算合格。
bool parseContentRange(const QByteArray &value, qint64 *first, qint64 *last, qint64 *total)
{
    if (!value.toLower().startsWith("bytes ")) return false;
    const QByteArray spec = value.mid(6).trimmed();
    const qsizetype dash = spec.indexOf('-');
    const qsizetype slash = spec.indexOf('/');
    if (dash <= 0 || slash <= dash + 1) return false;
    return parseDecimal(QByteArrayView(spec).first(dash), first)
        && parseDecimal(QByteArrayView(spec).sliced(dash + 1, slash - dash - 1), last)
        && parseDecimal(QByteArrayView(spec).sliced(slash + 1), total) && *first <= *last && *last < *total;
}

// 应答头结尾（空行之后）的位置，还没收到空行时为 -1。行尾可以是 CRLF 或单独的 LF。
qsizetype headEnd(const QByteArray &buffer)
{
    qsizetype lineStart = 0;
    while (true) {
        const qsizetype newline = buffer.indexOf('\n', lineStart);
        if (newline < 0) return -1;
        const qsizetype length = newline - lineStart;
        if (length == 0 || (length == 1 && buffer.at(lineStart) == '\r')) return newline + 1;
        lineStart = newline + 1;
    }
}

bool isRedirectStatus(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

} // namespace

struct PackageDownload::ResponseHead {
    int status = 0;
    QList<QPair<QByteArray, QByteArray>> fields; // 名称已转小写，值去掉首尾空白

    QList<QByteArray> values(const char *name) const
    {
        QList<QByteArray> found;
        for (const auto &field : fields) {
            if (field.first == name) found << field.second;
        }
        return found;
    }

    // 状态行只认 HTTP/1.0 与 HTTP/1.1，状态码三位数；1xx 不会出现（请求不带 Expect），按应答有误处理。
    // 头部行必须是 "名称: 值"，不接受续行。
    bool parse(const QByteArray &head)
    {
        const QList<QByteArray> lines = head.split('\n');
        for (qsizetype i = 0; i < lines.size(); ++i) {
            QByteArray line = lines.at(i);
            if (line.endsWith('\r')) line.chop(1);
            if (i == 0) {
                qint64 code = 0;
                if ((!line.startsWith("HTTP/1.1 ") && !line.startsWith("HTTP/1.0 ")) || line.size() < 12
                    || (line.size() > 12 && line.at(12) != ' ')
                    || !parseDecimal(QByteArrayView(line).sliced(9, 3), &code) || code < 200 || code > 599)
                    return false;
                status = int(code);
                continue;
            }
            if (line.isEmpty()) break;
            const qsizetype colon = line.indexOf(':');
            if (colon <= 0 || line.first(colon).contains(' ') || line.first(colon).contains('\t')) return false;
            fields.append({line.first(colon).toLower(), line.mid(colon + 1).trimmed()});
        }
        return status != 0;
    }
};

bool redirectAllowed(const QUrl &from, const QUrl &to, const std::function<bool(const QUrl &)> &urlAllowed)
{
    if (!urlAllowed || !urlAllowed(to)) return false;
    return from.scheme() != QLatin1String("https") || to.scheme() == QLatin1String("https");
}

PackageDownload::PackageDownload(QObject *parent) : QObject(parent) {}

void PackageDownload::start(const Request &request)
{
    if (m_started) return;
    m_started = true;
    m_request = request;
    m_url = request.url;
    // 回到事件循环再连：地址不被允许或连接立即出错时，finished 也不会在 start() 返回前发出。
    QMetaObject::invokeMethod(this, &PackageDownload::begin, Qt::QueuedConnection);
}

void PackageDownload::abort()
{
    if (m_started) finish(false, QStringLiteral("aborted"));
}

QUrl PackageDownload::url() const
{
    return m_url;
}

int PackageDownload::httpStatus() const
{
    return m_status;
}

void PackageDownload::begin()
{
    if (m_finished) return;
    if (!isHttpUrl(m_url) || !m_request.urlAllowed || !m_request.urlAllowed(m_url)) {
        finish(false, QStringLiteral("disallowed URL"));
        return;
    }
    openConnection();
}

void PackageDownload::openConnection()
{
    m_stage = Stage::Head;
    m_buffer.clear();
    const QNetworkProxy proxy =
        m_request.proxyFor ? m_request.proxyFor(m_url) : QNetworkProxy(QNetworkProxy::NoProxy);
    // DefaultProxy（含默认构造的 QNetworkProxy()）会让套接字落到应用级默认代理上，等于调用方没有决定：不连接。
    if (proxy.type() == QNetworkProxy::DefaultProxy) {
        finish(false, QStringLiteral("no proxy decision"));
        return;
    }

    auto *socket = new QSslSocket(this);
    m_socket = socket;
    // 读缓冲保持不设上限，不调用 setReadBufferSize：读缓冲封顶时，Qt 6.10.1 的 HTTP 代理通道和 SOCKS5 通道
    // 会丢读通知，数据停在下层套接字里不再发 readyRead，下载就卡住（QNetworkAccessManager 固定 64 KB，
    // 实测经 HTTP 代理 0/7 完成）。不设上限时两种通道都没有复现。每次 readyRead 都会读空缓冲，内存不会越积越多。
    socket->setProxy(proxy);
    connect(socket, &QIODevice::readyRead, this, &PackageDownload::readSocket);
    connect(socket, &QAbstractSocket::errorOccurred, this, &PackageDownload::socketFailed);
    connect(socket, &QAbstractSocket::disconnected, this, &PackageDownload::peerClosed);
    const bool tls = m_url.scheme() == QLatin1String("https");
    const quint16 port = quint16(m_url.port(tls ? 443 : 80));
    if (tls) {
        // 证书按 Qt 的默认设置校验；握手或校验失败就是失败。
        connect(socket, &QSslSocket::encrypted, this, &PackageDownload::sendRequest);
        socket->connectToHostEncrypted(m_url.host(), port, m_url.host());
    } else {
        // 明文地址只会是回环自测源。
        connect(socket, &QAbstractSocket::connected, this, &PackageDownload::sendRequest);
        socket->connectToHost(m_url.host(), port);
    }
}

void PackageDownload::sendRequest()
{
    QByteArray target = m_url.toEncoded(QUrl::RemoveScheme | QUrl::RemoveAuthority | QUrl::RemoveFragment);
    if (!target.startsWith('/')) target.prepend('/');
    QByteArray host = m_url.host(QUrl::FullyEncoded).toLatin1();
    if (host.contains(':')) host = '[' + host + ']';
    const int defaultPort = m_url.scheme() == QLatin1String("https") ? 443 : 80;
    if (m_url.port() != -1 && m_url.port() != defaultPort) host += ':' + QByteArray::number(m_url.port());

    QByteArray request = "GET " + target + " HTTP/1.1\r\nHost: " + host + "\r\n";
    if (!m_request.userAgent.isEmpty()) request += "User-Agent: " + m_request.userAgent + "\r\n";
    request += "Accept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n";
    if (m_request.resumeFrom > 0) request += "Range: bytes=" + QByteArray::number(m_request.resumeFrom) + "-\r\n";
    request += "\r\n";
    m_socket->write(request);
}

void PackageDownload::readSocket()
{
    const QByteArray data = m_socket->readAll();
    if (data.isEmpty()) return;
    if (m_stage == Stage::Head) readHead(data);
    else readBody(data);
}

// 先处理套接字里还没读的数据：出错前已经收到的正文照样交出（续传时能少下一点）。
// 处理中已经结束，或跟着跳转换了连接时返回 false，这条连接的出错或断开就不用再管。
bool PackageDownload::drainSocket()
{
    const QSslSocket *socket = m_socket;
    if (socket->bytesAvailable() > 0) readSocket();
    return !m_finished && m_socket == socket;
}

void PackageDownload::socketFailed()
{
    if (m_socket->error() == QAbstractSocket::RemoteHostClosedError) {
        peerClosed();
        return;
    }
    const QString error = m_socket->errorString();
    if (drainSocket()) finish(false, error);
}

void PackageDownload::peerClosed()
{
    if (!drainSocket()) return;
    if (m_stage == Stage::Body && m_framing == Framing::UntilClose) {
        finish(true, {});
        return;
    }
    finish(false, m_stage == Stage::Body ? QStringLiteral("connection closed before the body was complete")
                                         : QStringLiteral("connection closed before the response headers were complete"));
}

void PackageDownload::readHead(const QByteArray &data)
{
    m_buffer += data;
    // 开头不是 "HTTP/" 就不是 HTTP 应答，不必等到 64 KB 或对方断开。
    static constexpr QByteArrayView prefix("HTTP/");
    const qsizetype checked = qMin(m_buffer.size(), prefix.size());
    if (QByteArrayView(m_buffer).first(checked) != prefix.first(checked)) {
        finish(false, MalformedResponse);
        return;
    }
    const qsizetype end = headEnd(m_buffer);
    if (end < 0 ? m_buffer.size() > MaxHeadBytes : end > MaxHeadBytes) {
        finish(false, HeadersTooLarge);
        return;
    }
    if (end < 0) return;
    ResponseHead head;
    if (!head.parse(m_buffer.first(end))) {
        finish(false, MalformedResponse);
        return;
    }
    const QByteArray rest = m_buffer.mid(end);
    m_buffer.clear();
    handleHead(head, rest);
}

void PackageDownload::handleHead(const ResponseHead &head, const QByteArray &rest)
{
    const int status = head.status;
    if (isRedirectStatus(status)) {
        // 相对地址按当前地址解析。Location 为空或指回当前地址（片段不算）时不跟，免得同一个地址连上 5 次。
        const QByteArray location = head.values("location").value(0);
        const QUrl target = m_url.resolved(QUrl::fromEncoded(location));
        if (!location.isEmpty() && target.adjusted(QUrl::RemoveFragment) != m_url.adjusted(QUrl::RemoveFragment)) {
            followRedirect(target);
            return;
        }
    }
    // 最终应答，状态码照实记下。没有可跟的 Location 的跳转状态码也算，按意外的状态码失败。
    m_status = status;
    const bool success = status == 200 || status == 206;
    qint64 rangeStart = -1;
    qint64 totalSize = -1;
    if (success && (!chooseFraming(head) || (status == 206 && !checkPartial(head, &rangeStart, &totalSize)))) {
        finish(false, MalformedResponse);
        return;
    }
    if (status == 200) {
        rangeStart = 0;
        if (m_framing == Framing::Length) totalSize = m_remaining;
    }
    emit responseStarted(status, rangeStart, totalSize);
    if (m_finished) return;
    if (!success) {
        finish(false, QStringLiteral("unexpected HTTP status"));
        return;
    }
    m_stage = Stage::Body;
    if (m_framing == Framing::Length && m_remaining == 0) {
        finish(true, {});
        return;
    }
    if (!rest.isEmpty()) readBody(rest);
}

// 206 必须与请求对得上：只有一个 Content-Range，"bytes <首>-<尾>/<总长>" 合格；首等于请求的 resumeFrom
// （没带 Range 的请求不该收到 206）；尾是总长减一（请求的是到结尾的范围）；按长度收时
// Content-Length 等于尾减首加一。分块传输时 Content-Length 本来就不算，不比较。
bool PackageDownload::checkPartial(const ResponseHead &head, qint64 *first, qint64 *total) const
{
    const QList<QByteArray> ranges = head.values("content-range");
    qint64 start = 0;
    qint64 last = 0;
    qint64 size = 0;
    if (ranges.size() != 1 || !parseContentRange(ranges.first(), &start, &last, &size)) return false;
    if (m_request.resumeFrom <= 0 || start != m_request.resumeFrom || last != size - 1) return false;
    if (m_framing == Framing::Length && m_remaining != last - start + 1) return false;
    *first = start;
    *total = size;
    return true;
}

void PackageDownload::followRedirect(const QUrl &target)
{
    if (++m_redirects > MaxRedirects) {
        finish(false, QStringLiteral("too many redirects"));
        return;
    }
    // 先判定再断开旧连接，不允许的目标一次都不连。
    if (!isHttpUrl(target) || !redirectAllowed(m_url, target, m_request.urlAllowed)) {
        finish(false, QStringLiteral("redirect to a disallowed URL"));
        return;
    }
    closeSocket();
    m_url = target;
    emit redirected(target);
    if (m_finished) return;
    openConnection();
}

// Transfer-Encoding 只认 chunked（这时不看 Content-Length）；别的传输编码、不是纯数字或互相矛盾的
// Content-Length 都算应答有误。两者都没有就收到对方断开为止。
bool PackageDownload::chooseFraming(const ResponseHead &head)
{
    const QList<QByteArray> encodings = head.values("transfer-encoding");
    if (!encodings.isEmpty()) {
        QList<QByteArray> codings;
        for (const QByteArray &value : encodings) {
            for (const QByteArray &coding : value.split(',')) {
                if (!coding.trimmed().isEmpty()) codings << coding.trimmed().toLower();
            }
        }
        if (codings != QList<QByteArray>{"chunked"}) return false;
        m_framing = Framing::Chunked;
        m_chunkStage = ChunkStage::Size;
        return true;
    }
    const QList<QByteArray> lengths = head.values("content-length");
    if (lengths.isEmpty()) {
        m_framing = Framing::UntilClose;
        return true;
    }
    qint64 length = -1;
    for (const QByteArray &value : lengths) {
        qint64 parsed = 0;
        if (!parseDecimal(value, &parsed) || (length >= 0 && parsed != length)) return false;
        length = parsed;
    }
    m_framing = Framing::Length;
    m_remaining = length;
    return true;
}

void PackageDownload::readBody(const QByteArray &data)
{
    switch (m_framing) {
    case Framing::UntilClose:
        deliver(data);
        return;
    case Framing::Length: {
        // 超出 Content-Length 的字节不算正文。
        const qsizetype take = qsizetype(qMin<qint64>(m_remaining, data.size()));
        m_remaining -= take;
        if (!deliver(take == data.size() ? data : data.first(take))) return;
        if (m_remaining == 0) finish(true, {});
        return;
    }
    case Framing::Chunked:
        readChunked(data);
        return;
    }
}

void PackageDownload::readChunked(const QByteArray &data)
{
    qsizetype pos = 0;
    while (!m_finished) {
        if (m_chunkStage == ChunkStage::Data) {
            if (pos == data.size()) return;
            const qsizetype take = qsizetype(qMin<qint64>(m_remaining, data.size() - pos));
            const QByteArray piece = take == data.size() ? data : data.sliced(pos, take);
            pos += take;
            m_remaining -= take;
            if (m_remaining == 0) m_chunkStage = ChunkStage::DataEnd;
            if (!deliver(piece)) return;
            continue;
        }
        // 块头、块尾的 CRLF 和尾部头都按行收。一行可能分几次到达，没收完的部分留在 m_buffer。
        const qsizetype newline = data.indexOf('\n', pos);
        if (newline < 0) {
            m_buffer.append(data.constData() + pos, data.size() - pos);
            const bool trailer = m_chunkStage == ChunkStage::Trailer;
            if (m_buffer.size() > (trailer ? MaxHeadBytes - m_trailerBytes : MaxChunkLineBytes))
                finish(false, trailer ? HeadersTooLarge : MalformedResponse);
            return;
        }
        QByteArray line = std::exchange(m_buffer, {});
        line.append(data.constData() + pos, newline - pos);
        pos = newline + 1;
        if (line.endsWith('\r')) line.chop(1);
        if (!takeChunkLine(line)) return;
    }
}

// 处理分块编码里的一行（不含行尾）。出错或正文收完时结束下载并返回 false。
bool PackageDownload::takeChunkLine(const QByteArray &line)
{
    switch (m_chunkStage) {
    case ChunkStage::Size: {
        const qsizetype semicolon = line.indexOf(';');
        qint64 size = 0;
        if (!parseHex((semicolon < 0 ? line : line.first(semicolon)).trimmed(), &size)) {
            finish(false, MalformedResponse);
            return false;
        }
        m_remaining = size;
        m_chunkStage = size == 0 ? ChunkStage::Trailer : ChunkStage::Data;
        return true;
    }
    case ChunkStage::DataEnd:
        if (!line.isEmpty()) {
            finish(false, MalformedResponse);
            return false;
        }
        m_chunkStage = ChunkStage::Size;
        return true;
    case ChunkStage::Trailer:
        if (line.isEmpty()) {
            finish(true, {});
            return false;
        }
        m_trailerBytes += line.size() + 2;
        if (m_trailerBytes > MaxHeadBytes) {
            finish(false, HeadersTooLarge);
            return false;
        }
        return true;
    case ChunkStage::Data:
        break;
    }
    return true;
}

// 交出一段正文。槽里调用了 abort() 时返回 false，调用方不再处理剩下的数据。
bool PackageDownload::deliver(const QByteArray &chunk)
{
    if (!chunk.isEmpty()) emit bodyReceived(chunk);
    return !m_finished;
}

void PackageDownload::finish(bool ok, const QString &error)
{
    if (m_finished) return;
    m_finished = true;
    closeSocket();
    emit finished(ok, ok ? QString() : error);
}

// 断开并稍后删除当前连接。可能正处在这个套接字自己的信号里，所以先断开它到本对象的连接，
// 再 abort()，用 deleteLater() 删除。
void PackageDownload::closeSocket()
{
    QSslSocket *socket = std::exchange(m_socket, nullptr);
    if (!socket) return;
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
}
