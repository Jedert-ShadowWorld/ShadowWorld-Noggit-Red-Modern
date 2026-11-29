#include "MappingBrowser.hpp"

#include <QBuffer>
#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace Noggit::Mapping
{
  namespace
  {
    void reply(QTcpSocket* socket, QByteArray const& status, QByteArray const& type = "text/plain",
               QByteArray const& body = {}, QByteArray const& extra = {})
    {
      socket->write("HTTP/1.1 " + status + "\r\nConnection: close\r\nCache-Control: no-store\r\n"
                    "Referrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n"
                    "Cross-Origin-Resource-Policy: same-origin\r\nX-Frame-Options: DENY\r\n"
                    "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
                    "style-src 'unsafe-inline'; img-src blob:; connect-src 'self'; "
                    "base-uri 'none'; frame-ancestors 'none'\r\n"
                    "Content-Type: " + type + "\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n" + extra + "\r\n");
      socket->write(body);
      socket->disconnectFromHost();
    }
  }

  MappingBrowser::MappingBrowser(std::function<void()> requestPaint, std::function<BrowserFrame()> capture,
                                 std::function<QJsonObject(QJsonObject const&)> pick,
                                 std::function<QJsonObject(QJsonObject const&)> navigate, QObject* parent)
    : QObject(parent), _requestPaint(std::move(requestPaint)), _capture(std::move(capture)),
      _pick(std::move(pick)), _navigate(std::move(navigate))
  {
    connect(&_server, &QTcpServer::newConnection, this, &MappingBrowser::accept);
  }

  MappingBrowser::~MappingBrowser() { stop(); }

  QUrl MappingBrowser::url(bool control)
  {
    if (!_server.isListening())
    {
      if (!_server.listen(QHostAddress::LocalHost, 0))
        throw std::runtime_error(_server.errorString().toStdString());
      _path = "/" + QUuid::createUuid().toByteArray(QUuid::WithoutBraces) + "/";
      _cameraPath = "/" + QUuid::createUuid().toByteArray(QUuid::WithoutBraces) + "/";
    }
    return QUrl::fromEncoded("http://127.0.0.1:" + QByteArray::number(_server.serverPort()) + (control ? _cameraPath : _path));
  }

  void MappingBrowser::stop()
  {
    _server.close();
    auto clients = _clients;
    for (auto* socket : clients) socket->abort();
    _waiting.clear();
    _age.invalidate();
    _jpeg.clear();
    _path.clear();
    _cameraPath.clear();
  }

  void MappingBrowser::accept()
  {
    while (auto* socket = _server.nextPendingConnection())
    {
      if (_clients.size() >= 16)
      {
        socket->abort();
        socket->deleteLater();
        continue;
      }
      _clients.insert(socket);
      socket->setReadBufferSize(8193);
      connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
        _clients.remove(socket);
        _waiting.remove(socket);
        socket->deleteLater();
      });
      connect(socket, &QTcpSocket::readyRead, this, [this, socket] { request(socket); });
      QTimer::singleShot(4000, socket, [this, socket] {
        if (_waiting.remove(socket)) reply(socket, "503 Service Unavailable");
        else socket->abort();
      });
      if (socket->bytesAvailable()) request(socket);
    }
  }

  void MappingBrowser::request(QTcpSocket* socket)
  {
    QByteArray buffer = socket->peek(8193);
    if (buffer.size() > 8192) return reply(socket, "431 Request Header Fields Too Large");
    int end = buffer.indexOf("\r\n\r\n");
    if (end < 0) return;
    disconnect(socket, &QTcpSocket::readyRead, this, nullptr);
    socket->read(end + 4);
    auto lines = buffer.left(end).split('\n');
    auto line = lines.takeFirst().trimmed().split(' ');
    if (line.size() != 3 || !line[1].startsWith('/')) return reply(socket, "400 Bad Request");
    auto route = line[1].split('?').first();
    bool control = route.startsWith(_cameraPath);
    auto const& prefix = control ? _cameraPath : _path;
    bool navigation = control && route == prefix + "camera";
    if (line[0] != (navigation ? "POST" : "GET")) return reply(socket, "405 Method Not Allowed", "text/plain", {},
                                                               navigation ? "Allow: POST\r\n" : "Allow: GET\r\n");
    QByteArray authority = "127.0.0.1:" + QByteArray::number(_server.serverPort());
    int hosts = 0;
    bool sameOrigin = false;
    for (auto const& header : lines)
    {
      int colon = header.indexOf(':');
      if (colon < 1) return reply(socket, "400 Bad Request");
      auto key = header.left(colon).toLower();
      auto value = header.mid(colon + 1).trimmed();
      if (key == "host" && (++hosts != 1 || value != authority)) return reply(socket, "403 Forbidden");
      if (key == "origin")
      {
        if (value != "http://" + authority) return reply(socket, "403 Forbidden");
        sameOrigin = true;
      }
    }
    if (hosts != 1) return reply(socket, "400 Bad Request");
    QUrlQuery query(QUrl::fromEncoded(line[1].replace('+', "%20")));
    if (navigation)
    {
      if (!sameOrigin) return reply(socket, "403 Forbidden");
      // A bodyless POST keeps each camera gesture a single bounded request.
      auto command = QJsonDocument::fromJson(query.queryItemValue("command", QUrl::FullyDecoded).toUtf8());
      if (!command.isObject()) return reply(socket, "400 Bad Request");
      try
      {
        auto result = _navigate(command.object());
        _age.invalidate();
        return reply(socket, "200 OK", "application/json", QJsonDocument(result).toJson(QJsonDocument::Compact));
      }
      catch (std::exception const& ex)
      {
        return reply(socket, "409 Conflict", "application/json",
                     QJsonDocument(QJsonObject{{"error", QString::fromUtf8(ex.what())}}).toJson(QJsonDocument::Compact));
      }
    }
    if (route == prefix)
    {
      QFile html(":/mapping/viewer.html");
      if (!html.open(QIODevice::ReadOnly)) return reply(socket, "500 Internal Server Error");
      auto page = html.readAll();
      if (control) page.replace("data-navigation=\"off\"", "data-navigation=\"on\"");
      if (_side) page.replace("data-navigation=\"on\"", "data-navigation=\"on\" data-side=\"on\"");
      return reply(socket, "200 OK", "text/html; charset=utf-8", page);
    }
    if (route == prefix + "frame")
    {
      if (_age.isValid() && _age.elapsed() < (_side ? 500 : 180)) return sendFrame(socket);
      bool first = _waiting.isEmpty();
      _waiting.insert(socket);
      if (first && _side) QTimer::singleShot(0, this, &MappingBrowser::frameRendered);
      else if (first) _requestPaint();
      return;
    }
    if (route != prefix + "pick") return reply(socket, "404 Not Found");
    bool validU, validV;
    double u = query.queryItemValue("u").toDouble(&validU);
    double v = query.queryItemValue("v").toDouble(&validV);
    auto id = query.queryItemValue("view_id");
    if (!validU || !validV || !std::isfinite(u) || !std::isfinite(v) || u < 0 || u > 1 || v < 0 || v > 1 || id.size() != 64)
      return reply(socket, "400 Bad Request");
    try
    {
      auto hit = _pick({{"u", u}, {"v", v}, {"view_id", id}});
      reply(socket, "200 OK", "application/json", QJsonDocument(hit).toJson(QJsonDocument::Compact));
    }
    catch (std::exception const& ex)
    {
      reply(socket, "409 Conflict", "application/json",
            QJsonDocument(QJsonObject{{"error", QString::fromUtf8(ex.what())}}).toJson(QJsonDocument::Compact));
    }
  }

  void MappingBrowser::sendFrame(QTcpSocket* socket)
  {
    reply(socket, "200 OK", "image/jpeg", _jpeg, _frameHeaders);
  }

  void MappingBrowser::frameRendered()
  {
    if (_waiting.isEmpty()) return;
    QSet<QTcpSocket*> waiting;
    _waiting.swap(waiting);
    BrowserFrame frame;
    try { frame = _capture(); }
    catch (std::exception const&) { for (auto* socket : waiting) reply(socket, "503 Service Unavailable"); return; }
    auto& image = frame.image;
    if (std::max(image.width(), image.height()) > 1280)
      image = image.scaled(1280, 1280, Qt::KeepAspectRatio, Qt::FastTransformation);
    QBuffer encoded;
    if (!image.isNull() && encoded.open(QIODevice::WriteOnly) && image.save(&encoded, "JPEG", 78))
    {
      _jpeg = encoded.data();
      _frameHeaders = "X-Noggit-View: " + frame.viewId.toLatin1() + "\r\nX-Noggit-Map: " + QUrl::toPercentEncoding(frame.map) + "\r\n";
      _age.start();
      for (auto* socket : waiting) sendFrame(socket);
    }
    else for (auto* socket : waiting) reply(socket, "503 Service Unavailable");
  }
}
