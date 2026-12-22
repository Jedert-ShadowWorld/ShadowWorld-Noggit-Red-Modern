#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QSet>
#include <QTcpServer>
#include <QUrl>
#include <functional>

namespace Noggit::Mapping
{
  struct BrowserFrame
  {
    QImage image;
    QString viewId;
    QString map;
  };

  class MappingBrowser : public QObject
  {
  public:
    MappingBrowser(std::function<void()> requestPaint, std::function<BrowserFrame()> capture,
                   std::function<QJsonObject(QJsonObject const&)> pick,
                   std::function<QJsonObject(QJsonObject const&)> navigate, QObject* parent = nullptr);
    ~MappingBrowser() override;
    QUrl url(bool control = false);
    void stop();
    void frameRendered();
    void useSideView() { _side = true; }

  private:
    void accept();
    void request(QTcpSocket* socket);
    void sendFrame(QTcpSocket* socket);

    QTcpServer _server;
    QByteArray _path;
    bool _side = false;
    QByteArray _cameraPath;
    QSet<QTcpSocket*> _clients;
    QSet<QTcpSocket*> _waiting;
    QByteArray _jpeg, _frameHeaders;
    QElapsedTimer _age;
    std::function<void()> _requestPaint;
    std::function<BrowserFrame()> _capture;
    std::function<QJsonObject(QJsonObject const&)> _pick;
    std::function<QJsonObject(QJsonObject const&)> _navigate;
  };
}
