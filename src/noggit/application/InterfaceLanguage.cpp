// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/application/InterfaceLanguage.hpp>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QTranslator>
#include <QVBoxLayout>

namespace Noggit::InterfaceLanguage
{
  namespace
  {
    constexpr auto key = "interface/language";

    QJsonObject readJson(QString const& path)
    {
      QFile file(path);
      if (!file.open(QIODevice::ReadOnly))
        return {};
      return QJsonDocument::fromJson(file.readAll()).object();
    }

    QJsonObject const& catalogs()
    {
      static QJsonObject const data = [] {
        auto result = readJson(":/languages/catalog.json");
        QDir dir(QCoreApplication::applicationDirPath() + "/languages");
        QRegularExpression const code("^[a-z]{2,3}(_[A-Z]{2})?$");
        for (auto const& filename : dir.entryList({"*.json"}, QDir::Files))
        {
          QString const id = QFileInfo(filename).completeBaseName();
          if (!code.match(id).hasMatch() || id == "en")
            continue;
          auto const extra = readJson(dir.filePath(filename));
          auto merged = result.value(id).toObject();
          for (auto it = extra.begin(); it != extra.end(); ++it)
            if (!it.value().toString().trimmed().isEmpty())
              merged.insert(it.key(), it.value());
          if (!merged.value("_name").toString().isEmpty() && merged.size() > 1)
            result.insert(id, merged);
        }
        return result;
      }();
      return data;
    }

    class Translator final : public QTranslator
    {
      QJsonObject _strings;
    public:
      explicit Translator(QJsonObject const& strings) : QTranslator(qApp), _strings(strings) {}
      bool isEmpty() const override { return _strings.isEmpty(); }
      QString translate(char const* context, char const* source, char const*, int n) const override
      {
        if (!source || n >= 0)
          return {};
        auto const text = QString::fromUtf8(source);
        auto const specific = _strings.value(QString::fromUtf8(context) + "::" + text);
        return specific.isString() ? specific.toString() : _strings.value(text).toString();
      }
    };
  }

  void install()
  {
    auto const id = QSettings().value(key, "en").toString();
    if (id == "en" || !catalogs().contains(id))
      return;
    auto* qt = new QTranslator(qApp);
    if (qt->load("qtbase_" + id, QCoreApplication::applicationDirPath() + "/translations"))
      QCoreApplication::installTranslator(qt);
    QCoreApplication::installTranslator(new Translator(catalogs().value(id).toObject()));
  }

  QString label()
  {
    auto const local = QObject::tr("Language");
    return local == "Language" ? local : local + " / Language";
  }

  void choose(QWidget* parent)
  {
    QDialog dialog(parent);
    dialog.setWindowTitle(label());
    auto* layout = new QVBoxLayout(&dialog);
    auto* combo = new QComboBox(&dialog);
    combo->addItem("English", "en");
    auto const& packs = catalogs();
    for (auto it = packs.begin(); it != packs.end(); ++it)
      combo->addItem(it.value().toObject().value("_name").toString(), it.key());
    auto* notice = new QLabel(&dialog);
    notice->setTextFormat(Qt::PlainText);
    notice->setWordWrap(true);
    notice->setMinimumWidth(310);
    QObject::connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [=](int) {
      auto const pack = catalogs().value(combo->currentData().toString()).toObject();
      notice->setText(pack.value("Requires restart").toString("Requires restart"));
    });
    combo->setCurrentIndex(-1);
    QSettings settings;
    int const index = combo->findData(settings.value(key, "en").toString());
    combo->setCurrentIndex(index < 0 ? 0 : index);
    layout->addWidget(combo);
    layout->addWidget(notice);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted)
      settings.setValue(key, combo->currentData().toString());
  }
}
