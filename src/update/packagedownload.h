#ifndef PACKAGEDOWNLOAD_H
#define PACKAGEDOWNLOAD_H

#include <QByteArray>
#include <QNetworkProxy>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

class QSslSocket;

// 能否跟这次跳转：目标须通过 urlAllowed，且从 https 出发时目标也必须是 https。urlAllowed 为空时一律不跟。
bool redirectAllowed(const QUrl &from, const QUrl &to, const std::function<bool(const QUrl &)> &urlAllowed);

// 下载安装包用的 HTTP/1.1 GET：每条连接（含每次跳转）一个 QSslSocket、一个请求，读缓冲不设上限。
// QNetworkAccessManager 把 HTTPS 套接字的读缓冲固定为 64 KB，Qt 6.10.1 的 HTTP 代理与 SOCKS5 通道
// 在这个上限下会丢读通知，下载中途或末尾卡住，所以安装包不经它下载。
// 正文按到达顺序经 bodyReceived 交出，不在内部攒整个文件。自己不设超时：卡住由调用方计时并调用 abort()。
// 连到本对象信号的槽里可以调用 abort() 或 deleteLater()，不能直接 delete。
class PackageDownload final : public QObject
{
    Q_OBJECT

public:
    struct Request {
        QUrl url;
        QByteArray userAgent;
        qint64 resumeFrom = 0;                               // > 0 时带 "Range: bytes=<resumeFrom>-"
        std::function<QNetworkProxy(const QUrl &)> proxyFor; // 每建一条连接（含每次跳转）调用一次
        std::function<bool(const QUrl &)> urlAllowed;        // 起始地址和每个跳转目标都要通过
    };

    // finished 给出的几种固定错误文字（英文，只进日志）。调用方按它们区分原因，不另抄字面量。
    static constexpr QLatin1StringView DisallowedUrl{"disallowed URL"};                  // 起始地址不被允许
    static constexpr QLatin1StringView RedirectDisallowed{"redirect to a disallowed URL"}; // 跳转目标不被允许
    // 应答头不合格，或 200/206 的正文收法、206 的范围不合格（后两种 httpStatus() 照样给出状态码）
    static constexpr QLatin1StringView MalformedResponse{"malformed response"};

    explicit PackageDownload(QObject *parent = nullptr);

    // 每个对象只用一次，再次调用不起作用。连接在回到事件循环后才开始，finished 不会在 start() 里发出。
    // proxyFor 为空时直连（明确的 NoProxy）。proxyFor 给出 DefaultProxy（含默认构造的 QNetworkProxy()）时
    // 不连接，按 finished(false, "no proxy decision") 结束，绝不落到应用级默认代理上。
    void start(const Request &request);
    // 还没结束时：断开，并发 finished(false, "aborted")。start() 之前或已经结束时不起作用。
    void abort();
    QUrl url() const; // 当前（最终）地址
    // 最终应答的状态码，还没收到（或应答头本身不合格）时为 0。正文的收法或 206 的范围不合格时
    // 照样给出状态码，结束原因是 "malformed response"。
    int httpStatus() const;

signals:
    void redirected(const QUrl &url);
    // 最终应答（不是跳转）的应答头收完且合格时恰好发一次。200：rangeStart 为 0，totalSize 取 Content-Length
    // （不知道时为 -1）；206：两者取自 Content-Range，这时范围已经核对过（起点等于 resumeFrom，一直到结尾）；
    // 别的状态码两者都是 -1。
    void responseStarted(int httpStatus, qint64 rangeStart, qint64 totalSize);
    void bodyReceived(const QByteArray &chunk);   // 只在状态码是 200 或 206 时发，按顺序、不重复
    void finished(bool ok, const QString &error); // 恰好一次；ok 时 error 为空。之后不再发任何信号

private:
    enum class Stage { Head, Body };
    enum class Framing { Length, Chunked, UntilClose };
    enum class ChunkStage { Size, Data, DataEnd, Trailer };
    struct ResponseHead;

    void begin();
    void openConnection();
    void sendRequest();
    void readSocket();
    bool drainSocket();
    void socketFailed();
    void peerClosed();
    void readHead(const QByteArray &data);
    void handleHead(const ResponseHead &head, const QByteArray &rest);
    void followRedirect(const QUrl &target);
    bool chooseFraming(const ResponseHead &head);
    bool checkPartial(const ResponseHead &head, qint64 *first, qint64 *total) const;
    void readBody(const QByteArray &data);
    void readChunked(const QByteArray &data);
    bool takeChunkLine(const QByteArray &line);
    bool deliver(const QByteArray &chunk);
    void finish(bool ok, const QString &error);
    void closeSocket();

    Request m_request;
    QUrl m_url;
    QSslSocket *m_socket = nullptr;
    QByteArray m_buffer; // 应答头，或分块编码里还不完整的一行
    Stage m_stage = Stage::Head;
    Framing m_framing = Framing::UntilClose;
    ChunkStage m_chunkStage = ChunkStage::Size;
    qint64 m_remaining = 0;    // Content-Length 正文或当前块还差的字节数
    qint64 m_trailerBytes = 0; // 分块编码尾部头已收的字节数
    int m_status = 0;
    int m_redirects = 0;
    bool m_started = false;
    bool m_finished = false;
};

#endif // PACKAGEDOWNLOAD_H
