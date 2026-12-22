#include "MappingEndpoint.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <stdexcept>

namespace Noggit::Mapping
{
  namespace
  {
    constexpr int maxRequest = 64 * 1024;
    QString uuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
  }

  Endpoint::Endpoint(QString path, Dispatch dispatch, QObject* parent)
    : QObject(parent), _path(std::move(path)), _dispatch(std::move(dispatch)), _lock(_path + ".lock")
  {
    _lock.setStaleLockTime(0);
    connect(&_server, &QTcpServer::newConnection, this, &Endpoint::acceptConnections);
  }

  Endpoint::~Endpoint() { stop(); }

  void Endpoint::start()
  {
    if (_server.isListening()) return;
    if (!QDir().mkpath(QFileInfo(_path).absolutePath()))
      throw std::runtime_error("Could not create the mapping session directory.");
    if (!_lock.tryLock(0))
      throw std::runtime_error("The mapping session is in use or cannot be locked. Check other open Noggit maps.");
    if (!_server.listen(QHostAddress::LocalHost, 0))
    {
      _lock.unlock();
      throw std::runtime_error(_server.errorString().toStdString());
    }
    _token = uuid() + uuid();
    _session = uuid();
    auto data = QJsonDocument(QJsonObject{{"host", "127.0.0.1"}, {"port", _server.serverPort()},
                                         {"token", _token}, {"mapSession", _session}}).toJson();
    QSaveFile file(_path);
    if (!file.open(QIODevice::WriteOnly)
        || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        || file.write(data) != data.size() || !file.commit())
    {
      stop();
      throw std::runtime_error("Could not publish the local mapping session: " + file.errorString().toStdString());
    }
  }

  void Endpoint::stop()
  {
    if (!_lock.isLocked()) return;
    _server.close();
    for (auto* socket : _server.findChildren<QTcpSocket*>()) socket->abort();
    QFile::remove(_path);
    _recentIds.clear();
    _token.clear();
    _session.clear();
    _lock.unlock();
  }

  void Endpoint::acceptConnections()
  {
    while (_server.hasPendingConnections())
    {
      auto* socket = _server.nextPendingConnection();
      connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
      if (_server.findChildren<QTcpSocket*>().size() > 16)
      {
        socket->abort();
        continue;
      }
      socket->setReadBufferSize(maxRequest + 1);
      QTimer::singleShot(10000, socket, [socket] {
        if (!socket->property("received").toBool()) socket->abort();
      });
      connect(socket, &QTcpSocket::readyRead, this, [this, socket] { readCommand(socket); });
      if (socket->bytesAvailable()) readCommand(socket);
    }
  }

  void Endpoint::readCommand(QTcpSocket* socket)
  {
    if (socket->property("received").toBool()) return;
    if (socket->bytesAvailable() > maxRequest)
    {
      socket->abort();
      return;
    }
    if (!socket->canReadLine()) return;
    socket->setProperty("received", true);
    QPointer<QTcpSocket> connection(socket);
    auto request = QJsonDocument::fromJson(socket->readLine()).object();
    auto id = request.value("id").toString();
    QJsonObject reply{{"id", id}, {"ok", false}};
    try
    {
      if (!_server.isListening() || request.value("token").toString() != _token
          || request.value("mapSession").toString() != _session)
        throw std::runtime_error("Invalid or expired mapping session.");
      if (QUuid(id).isNull() || !request.value("arguments").isObject() || !request.value("tool").isString())
        throw std::runtime_error("Invalid mapping command.");
      if (_busy) throw std::runtime_error("The editor is processing another mapping command.");
      if (_recentIds.contains(id)) throw std::runtime_error("This request ID was already processed.");
      _recentIds.enqueue(id);
      if (_recentIds.size() > 256) _recentIds.dequeue();
      QScopedValueRollback<bool> executing(_busy, true);
      reply.insert("result", _dispatch(request["tool"].toString(), request["arguments"].toObject()));
      reply.insert("ok", true);
    }
    catch (std::exception const& e) { reply.insert("error", QString::fromUtf8(e.what())); }
    if (!connection || socket->state() != QAbstractSocket::ConnectedState) return;
    QTimer::singleShot(15000, socket, [socket] { socket->abort(); });
    socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
    socket->disconnectFromHost();
  }
}
