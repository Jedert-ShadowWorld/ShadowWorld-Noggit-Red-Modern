#include <noggit/project/ListfileUpdate.hpp>
#include <QCoreApplication>
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>

void require(bool value, char const* message) { if (!value) throw std::runtime_error(message); }
void write(QString const& path, QByteArray const& bytes)
{
  QFile file(path);
  require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "Fixture write failed");
}
QByteArray read(QString const& path) { QFile file(path); require(file.open(QIODevice::ReadOnly), "Fixture read failed"); return file.readAll(); }
int main(int argc, char** argv)
{
  QCoreApplication app(argc, argv);
  auto log = [](QString const& text) { std::cout << text.toStdString() << '\n'; };
  QString error;
  if (argc == 3 && QString::fromLocal8Bit(argv[1]) == "--live")
    return Noggit::Project::refreshListfile(QString::fromLocal8Bit(argv[2]), error, log) ? 0 : 1;
  try
  {
    QTemporaryDir dir;
    auto const path = dir.path() + "/listfile.csv";
    QByteArray const old = "100;old.blp\n", updated = "101;new.blp\n";
    write(path, old);
    int downloads = 0;
    int checks = 0;
    qint64 now = 1800000000;
    int asset_id = 1;
    QByteArray body = old;
    bool offline = false, not_modified = false, truncated = false, wrong_digest = false;
    auto transport = [&](QUrl const&, QByteArray const& etag, Noggit::Project::ListfileSink const& sink, bool download) {
      if (!download) ++checks;
      if (offline) return Noggit::Project::ListfileHttpResult{};
      if (!download)
      {
        if (not_modified) {
          require(etag == "release-etag", "Conditional ETag not sent");
          return Noggit::Project::ListfileHttpResult{304, {}, true};
        }
        auto const digest = wrong_digest ? QByteArray(64, '0') : QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
        QJsonObject asset{{"name", "community-listfile.csv"}, {"id", asset_id}, {"size", body.size()},
          {"browser_download_url", "https://github.com/wowdev/wow-listfile/releases/download/test/community-listfile.csv"},
          {"digest", "sha256:" + QString::fromLatin1(digest)}};
        sink(QJsonDocument(QJsonObject{{"assets", QJsonArray{asset}}}).toJson());
        return Noggit::Project::ListfileHttpResult{200, "release-etag", true};
      }
      ++downloads;
      sink(truncated ? body.left(3) : body);
      return Noggit::Project::ListfileHttpResult{200, {}, true};
    };
    auto refresh = [&] { return Noggit::Project::refreshListfile(dir.path(), error, log, transport, now); };
    auto due = [&] { now += 6 * 60 * 60; return refresh(); };
    require(refresh() && downloads == 0 && read(path) == old, "Matching digest downloaded CSV");
    auto count = checks;
    require(refresh() && checks == count && downloads == 0, "Warm startup performed a network request");
    not_modified = true;
    require(due() && checks == count + 1 && downloads == 0, "Expired cache did not perform conditional GET");
    count = checks;
    require(refresh() && checks == count, "304 did not renew the check interval");
    not_modified = false;
    require(due() && downloads == 0, "Same asset downloaded CSV");
    body = updated; ++asset_id;
    require(due() && downloads == 1 && read(path) == updated, "New asset not installed");
    count = checks;
    require(refresh() && checks == count && downloads == 1, "Fresh download checked again on next startup");
    body = "102;next.blp\n"; ++asset_id; truncated = true;
    require(due() && read(path) == updated, "Truncated download damaged local file");
    count = checks;
    require(refresh() && checks == count, "Failed download retried on every project opening");
    now += 10 * 60;
    require(refresh() && checks == count + 1 && read(path) == updated, "Failed download did not retry after backoff");
    truncated = false; wrong_digest = true;
    require(due() && read(path) == updated, "Wrong hash damaged local file");
    wrong_digest = false; body = "<html>failure</html>"; ++asset_id;
    require(due() && read(path) == updated, "Invalid CSV damaged local file");
    offline = true;
    require(due() && error.isEmpty() && read(path) == updated, "Offline fallback failed");
    count = checks;
    require(refresh() && checks == count, "Offline startup made another blocking request");
    require(QFile::remove(path), "Could not remove fixture");
    require(!refresh() && !error.isEmpty(), "Missing local file accepted offline");
    offline = false; body = old; ++asset_id;
    require(refresh() && read(path) == old, "First-time download failed");
    count = checks;
    write(path, "999;edited-locally.blp\n");
    require(refresh() && checks == count + 1 && read(path) == old, "Changed local file reused stale cache");
    count = checks;
    --now;
    require(refresh() && checks == count + 1, "Clock rollback made cache valid indefinitely");
    require(QFile::remove(path + ".update.json"), "Could not remove metadata fixture");
    count = checks;
    require(refresh() && checks == count + 1, "Missing metadata did not revalidate existing CSV");
    std::cout << "PASS cache/ETag/expiry/backoff/digest/new-update/truncation/CSV/offline/missing/clock\n";
  }
  catch (std::exception const& error) { std::cerr << error.what() << '\n'; return 1; }
}
