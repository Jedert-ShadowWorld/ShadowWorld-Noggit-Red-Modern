#pragma once

#include <QJsonObject>
#include <QLockFile>
#include <QQueue>
#include <QTcpServer>
#include <functional>

namespace Noggit::Mapping
{
  // One enabled map per descriptor. Commands execute on the owning Qt thread.
  class Endpoint final : public QObject
  {
  public:
    using Dispatch = std::function<QJsonObject(QString const&, QJsonObject const&)>;
    Endpoint(QString path, Dispatch dispatch, QObject* parent = nullptr);
    ~Endpoint() override;
    void start();
    void stop();
    QString const& path() const { return _path; }

  private:
    void acceptConnections();
    void readCommand(QTcpSocket* socket);
    QString _path, _token, _session;
    Dispatch _dispatch;
    QLockFile _lock;
    QTcpServer _server;
    QQueue<QString> _recentIds;
    bool _busy = false;
  };
}
