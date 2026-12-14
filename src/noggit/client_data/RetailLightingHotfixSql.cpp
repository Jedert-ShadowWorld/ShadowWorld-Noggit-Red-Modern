#include "RetailLightingHotfixSql.hpp"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QTextStream>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace Noggit::ClientData
{
  namespace
  {
    QString removeComments(QString text)
    {
      QRegularExpression const comments(R"regex((?:"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')|(/\*.*?\*/|//[^\r\n]*))regex",
        QRegularExpression::DotMatchesEverythingOption);
      auto matches = comments.globalMatch(text);
      while (matches.hasNext())
      {
        auto const match = matches.next();
        if (match.capturedStart(1) < 0) continue;
        for (int at = match.capturedStart(1); at < match.capturedEnd(1); ++at)
          if (text[at] != '\r' && text[at] != '\n') text[at] = ' ';
      }
      return text;
    }

    QString readSource(QDir const& root, QString const& file)
    {
      QFile input(root.filePath(file));
      if (!input.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot read TrinityCore source " + input.fileName().toStdString());
      return removeComments(QString::fromUtf8(input.readAll()));
    }

    void requireUnconditional(QString const& source, int first, int last)
    {
      std::vector<bool> conditions;
      QRegularExpression const directive("^\\s*#\\s*(if|ifdef|ifndef|elif|else|endif)\\b(.*)$");
      int offset = 0;
      for (auto const& line : source.split('\n'))
      {
        auto const match = directive.match(line);
        if (match.hasMatch())
        {
          auto const kind = match.captured(1);
          if (kind == "endif")
          {
            if (!conditions.empty()) conditions.pop_back();
          }
          else if (kind == "else" || kind == "elif")
          {
            if (!conditions.empty()) conditions.back() = false;
          }
          else
          {
            // A conventional outer include guard has no configuration choice.
            auto const name = match.captured(2).trimmed();
            bool const guard = kind == "ifndef" && conditions.empty() && source.left(offset).trimmed().isEmpty()
              && QRegularExpression("^\\s*#\\s*define\\s+" + QRegularExpression::escape(name) + "\\s*(?:\\r?\\n|$)")
                   .match(source.mid(offset + line.size() + 1)).hasMatch();
            conditions.push_back(guard);
          }
        }
        if (offset + line.size() >= first && offset < last
            && std::find(conditions.begin(), conditions.end(), false) != conditions.end())
          throw std::runtime_error("Lighting registration has a conditional compilation branch. Supply an unconditional matching core source profile.");
        offset += line.size() + 1;
        if (offset >= last) break;
      }
    }

    QString requireMatch(QString const& text, QString const& expression, QString const& description, int capture = 1)
    {
      auto const match = QRegularExpression(expression, QRegularExpression::DotMatchesEverythingOption).match(text);
      if (!match.hasMatch())
        throw std::runtime_error("Unsupported TrinityCore source. Could not identify " + description.toStdString());
      requireUnconditional(text, match.capturedStart(), match.capturedEnd());
      return match.captured(capture);
    }

    QString structure(QString const& source, QString const& name)
    {
      return requireMatch(source, "struct\\s+" + QRegularExpression::escape(name) + "\\s*\\{(.*?)\\n\\};", name);
    }

    QString identifier(QString const& name)
    {
      if (!QRegularExpression("^[A-Za-z_][A-Za-z_0-9]*$").match(name).hasMatch())
        throw std::runtime_error("Unsupported SQL column or table name.");
      return '`' + name + '`';
    }

    QString hex(std::uint32_t value)
    {
      return "0x" + QString::number(value, 16).toUpper().rightJustified(8, '0');
    }

    struct Field
    {
      QString type;
      bool signedInteger;
      QString sqlName;
      std::size_t column;
    };

    struct Target
    {
      QString sqlTable;
      std::vector<Field> fields;
      std::vector<Field> wireFields;
    };

    std::uint32_t bits(QString const& type)
    {
      if (type == "FT_BYTE") return 8;
      if (type == "FT_SHORT") return 16;
      if (type == "FT_INT" || type == "FT_FLOAT") return 32;
      if (type == "FT_LONG") return 64;
      if (type == "FT_STRING_NOT_LOCALIZED") return 0;
      throw std::runtime_error("Unsupported or localized lighting field type " + type.toStdString());
    }

    void validateField(dbc::Column const& column, QString const& type)
    {
      auto const width = bits(type);
      bool const compatible = type == "FT_FLOAT" ? column.type == dbc::ValueType::Float
        : !width ? column.type == dbc::ValueType::String && !column.localized
        : (column.type == dbc::ValueType::SignedInteger || column.type == dbc::ValueType::UnsignedInteger)
          && column.storageBits == width;
      if (!compatible)
        throw std::runtime_error("Native and TrinityCore lighting fields differ at " + column.name);
    }

    Target targetFor(LightingSqlTable const& table, QString const& metadata, QString const& loadInfos,
      QString const& stores, QString const& statements)
    {
      auto const name = QString::fromStdString(table.name);
      bool const zonePoint = name == "ZoneLightPoint";
      if (name != "Light" && name != "LightData" && name != "LightParams" && name != "LightSkybox" && !zonePoint)
        throw std::runtime_error("Unsupported lighting table " + table.name);
      auto const meta = structure(metadata, name + "Meta");
      bool ok = false;
      auto const layout = requireMatch(meta, "\\.LayoutHash\\s*=\\s*(0x[0-9A-Fa-f]+)", name + " LayoutHash").toUInt(&ok, 0);
      if (!ok || !table.tableHash || layout != table.layoutHash)
        throw std::runtime_error(table.name + " layout does not match the selected TrinityCore. Use matching client/core definitions.");
      auto const index = requireMatch(meta, "\\.IndexField\\s*=\\s*(-?\\d+)", name + " index field").toInt();
      // LightData 12.1.7 carries its ID as the first field in the wire record.
      bool const inlineId = name == "LightData" && layout == 0x360DA016 && index == 0;

      std::vector<std::size_t> nativeColumns;
      auto const id = std::find_if(table.data.columns.begin(), table.data.columns.end(), [](auto const& column) { return column.id; });
      if (id == table.data.columns.end()) throw std::runtime_error(table.name + " has no native ID column.");
      if (inlineId ? (id->nonInline || id->physicalField != 0) : (index != -1 || !id->nonInline))
        throw std::runtime_error(table.name + " ID layout differs from TrinityCore.");
      nativeColumns.push_back(id - table.data.columns.begin());
      for (std::size_t i = 0; i < table.data.columns.size(); ++i)
      {
        auto const& column = table.data.columns[i];
        if (column.id) continue;
        // The WDC relationship block stores the parent separately. TrinityCore
        // serializes this field at its logical position in a hotfix record.
        if (column.nonInline && !(zonePoint && column.relation && column.name == "ZoneLightID"))
          throw std::runtime_error(table.name + " has an unsupported noninline relationship field.");
        nativeColumns.push_back(i);
      }
      std::sort(nativeColumns.begin() + 1, nativeColumns.end(), [&](auto left, auto right)
      {
        auto const& a = table.data.columns[left];
        auto const& b = table.data.columns[right];
        return std::tie(a.physicalField, a.arrayIndex) < std::tie(b.physicalField, b.arrayIndex);
      });
      if (zonePoint && (nativeColumns.size() != 5
          || table.data.columns[nativeColumns[1]].name != "Pos[0]"
          || table.data.columns[nativeColumns[2]].name != "Pos[1]"
          || table.data.columns[nativeColumns[3]].name != "PointOrder"
          || table.data.columns[nativeColumns[4]].name != "ZoneLightID"
          || !table.data.columns[nativeColumns[4]].nonInline
          || requireMatch(meta, "\\.ParentIndexField\\s*=\\s*(-?\\d+)", name + " parent index") != "2"
          || requireMatch(meta, "\\.FileFieldCount\\s*=\\s*(\\d+)", name + " file field count") != "2"))
        throw std::runtime_error("ZoneLightPoint parent relationship differs from the supported native layout.");

      Target target;
      QRegularExpression fieldPattern("\\.Type\\s*=\\s*(FT_[A-Z_]+)\\s*,\\s*\\.ArraySize\\s*=\\s*(\\d+)\\s*,\\s*\\.IsSigned\\s*=\\s*(true|false)");
      auto fields = fieldPattern.globalMatch(meta);
      std::size_t ordinal = inlineId ? 0 : 1;
      while (fields.hasNext())
      {
        auto const field = fields.next();
        for (int array = 0; array < field.captured(2).toInt(); ++array)
        {
          if (ordinal >= nativeColumns.size()) throw std::runtime_error(table.name + " field count differs from TrinityCore.");
          auto const column = nativeColumns[ordinal++];
          validateField(table.data.columns[column], field.captured(1));
          target.wireFields.push_back({field.captured(1), field.captured(3) == "true", {}, column});
        }
      }
      if (target.wireFields.empty() || ordinal != nativeColumns.size())
        throw std::runtime_error(table.name + " field count differs from TrinityCore.");

      // Tables without an active server store use TrinityCore's existing blob path.
      auto const declaration = QRegularExpression("DB2Storage<[^>]+>\\s+(\\w+)\\(\\s*\"" + name + "\\.db2\"").match(stores);
      if (!declaration.hasMatch())
      {
        if (stores.contains('"' + name + ".db2\""))
          throw std::runtime_error(table.name + " has an unrecognized TrinityCore store registration.");
        return target;
      }
      requireUnconditional(stores, declaration.capturedStart(), declaration.capturedEnd());
      auto const load = QRegularExpression("LOAD_DB2\\(\\s*" + declaration.captured(1) + "\\s*\\)").match(stores);
      if (!load.hasMatch())
        throw std::runtime_error(table.name + " server store exists but is not loaded.");
      requireUnconditional(stores, load.capturedStart(), load.capturedEnd());

      auto const info = structure(loadInfos, name + "LoadInfo");
      QRegularExpression infoField("\\.IsSigned\\s*=\\s*(true|false)\\s*,\\s*\\.Type\\s*=\\s*(FT_[A-Z_]+)\\s*,\\s*\\.Name\\s*=\\s*\"([A-Za-z_0-9]+)\"");
      auto infoFields = infoField.globalMatch(info);
      ordinal = 0;
      while (infoFields.hasNext())
      {
        auto const field = infoFields.next();
        if (ordinal >= nativeColumns.size()) throw std::runtime_error(table.name + " loader has extra fields.");
        auto const column = nativeColumns[ordinal++];
        validateField(table.data.columns[column], field.captured(2));
        target.fields.push_back({field.captured(2), field.captured(1) == "true", field.captured(3), column});
      }
      if (ordinal != nativeColumns.size()) throw std::runtime_error(table.name + " loader is incomplete.");
      auto const statement = requireMatch(info, "\\b(HOTFIX_SEL_[A-Z_]+)\\s*\\}", name + " prepared statement");
      auto const statementSource = requireMatch(statements,
        "PrepareStatement\\(\\s*" + statement + "\\s*,(.*?)CONNECTION_SYNCH\\s*\\)", statement);
      QString query;
      auto strings = QRegularExpression("\"([^\"]*)\"").globalMatch(statementSource);
      while (strings.hasNext()) query += strings.next().captured(1);
      auto const selected = requireMatch(query, "SELECT\\s+(.*?)\\s+FROM\\s+([A-Za-z_0-9]+)", statement + " columns");
      target.sqlTable = requireMatch(query, "SELECT\\s+(.*?)\\s+FROM\\s+([A-Za-z_0-9]+)", statement + " table", 2);
      identifier(target.sqlTable);
      auto const selectedColumns = selected.split(',');
      if (selectedColumns.size() != static_cast<int>(target.fields.size()))
        throw std::runtime_error(table.name + " prepared statement field count differs from its loader.");
      for (std::size_t i = 0; i < target.fields.size(); ++i)
        if (selectedColumns[i].trimmed() != target.fields[i].sqlName)
          throw std::runtime_error(table.name + " prepared statement field order differs from its loader.");
      return target;
    }

    std::uint64_t integerValue(dbc::CellValue const& value, std::uint32_t width)
    {
      std::uint64_t number;
      if (auto const* signedValue = std::get_if<std::int64_t>(&value)) number = static_cast<std::uint64_t>(*signedValue);
      else number = std::get<std::uint64_t>(value);
      return width == 64 ? number : number & ((std::uint64_t{1} << width) - 1);
    }

    QString sqlValue(dbc::CellValue const& value, Field const& field)
    {
      auto const width = bits(field.type);
      if (!width)
      {
        auto const text = QByteArray::fromStdString(std::get<std::string>(value));
        if (text.contains('\0')) throw std::runtime_error("Lighting name contains an embedded zero.");
        return text.isEmpty() ? "''" : "CONVERT(0x" + QString::fromLatin1(text.toHex()) + " USING utf8mb4)";
      }
      if (field.type == "FT_FLOAT")
      {
        auto const number = static_cast<float>(std::get<double>(value));
        if (!std::isfinite(number)) throw std::runtime_error("Lighting SQL contains a nonfinite float.");
        return QString::number(number, 'g', std::numeric_limits<float>::max_digits10);
      }
      auto const number = integerValue(value, width);
      if (field.signedInteger && (number & (std::uint64_t{1} << (width - 1))))
      {
        auto const extended = width == 64 ? number : number | (~std::uint64_t{0} << width);
        return QString::number(std::bit_cast<std::int64_t>(extended));
      }
      return QString::number(number);
    }

    QByteArray wireRow(dbc::Row const& row, Target const& target)
    {
      QByteArray bytes;
      for (auto const& field : target.wireFields)
      {
        auto const& value = row.cells.at(field.column);
        auto const width = bits(field.type);
        if (!width)
        {
          auto const text = QByteArray::fromStdString(std::get<std::string>(value));
          if (text.contains('\0')) throw std::runtime_error("Lighting name contains an embedded zero.");
          bytes += text;
          bytes += '\0';
          continue;
        }
        std::uint64_t number;
        if (field.type == "FT_FLOAT")
        {
          auto const v = static_cast<float>(std::get<double>(value));
          if (!std::isfinite(v)) throw std::runtime_error("Lighting blob contains a nonfinite float.");
          number = std::bit_cast<std::uint32_t>(v);
        }
        else number = integerValue(value, width);
        for (std::uint32_t byte = 0; byte < width / 8; ++byte)
          bytes += static_cast<char>((number >> (byte * 8)) & 0xff);
      }
      return bytes;
    }

    void validateReferences(std::vector<LightingSqlTable> const& tables)
    {
      std::map<std::string, std::set<std::uint32_t>> present, removed;
      for (auto const& table : tables)
      {
        auto const id = std::find_if(table.data.columns.begin(), table.data.columns.end(), [](auto const& col) { return col.id; });
        if (id == table.data.columns.end()) throw std::runtime_error(table.name + " has no ID column.");
        for (auto const& row : table.data.rows)
          present[table.name].insert(static_cast<std::uint32_t>(std::stoul(dbc::CellToString(row.cells.at(id - table.data.columns.begin())))));
        for (auto const& [record, operation] : table.operations)
          if (operation == "delete") removed[table.name].insert(record);
      }
      for (auto const& table : tables)
      {
        auto const id = std::find_if(table.data.columns.begin(), table.data.columns.end(), [](auto const& col) { return col.id; }) - table.data.columns.begin();
        for (std::size_t column = 0; column < table.data.columns.size(); ++column)
        {
          auto const& name = table.data.columns[column].name;
          std::string const target = table.name == "Light" && name.rfind("LightParamsID[", 0) == 0 ? "LightParams"
            : table.name == "LightParams" && name == "LightSkyboxID" ? "LightSkybox"
            : table.name == "LightData" && name == "LightParamID" ? "LightParams"
            : table.name == "ZoneLightPoint" && name == "ZoneLightID" ? "ZoneLight" : "";
          if (target.empty()) continue;
          for (auto const& row : table.data.rows)
          {
            auto const record = static_cast<std::uint32_t>(std::stoul(dbc::CellToString(row.cells.at(id))));
            auto const reference = static_cast<std::uint32_t>(std::stoul(dbc::CellToString(row.cells.at(column))));
            if (reference && (table.operations.contains(record) || removed[target].contains(reference))
                && !present[target].contains(reference))
              throw std::runtime_error(table.name + " " + std::to_string(record) + " references missing " + target + " " + std::to_string(reference));
          }
        }
      }
    }
  }

  LightingSqlOutput makeRetailLightingHotfixSql(std::vector<LightingSqlTable> const& tables,
    RetailLightingExportOptions const& options, std::uint32_t build)
  {
    if (options.pushId < 1 || options.firstUniqueId < 1 || options.lastUniqueId < options.firstUniqueId || !build)
      throw std::runtime_error("Supply a reserved positive Push ID and inclusive first/last Unique ID range for the client build.");
    std::uint64_t count = 0;
    for (auto const& table : tables) count += table.operations.size();
    if (!count) throw std::runtime_error("Save DB2 lighting changes before exporting a hotfix.");
    auto const lastUnique = std::uint64_t{options.firstUniqueId} + count - 1;
    if (lastUnique > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("The reserved Unique ID range is too small.");
    if (lastUnique > options.lastUniqueId)
      throw std::runtime_error("The reserved Unique ID range is too small for " + std::to_string(count) + " saved lighting records.");
    validateReferences(tables);

    QDir const core(options.coreSourceDirectory);
    auto const metadata = readSource(core, "src/server/game/DataStores/DB2Metadata.h");
    auto const loadInfos = readSource(core, "src/server/game/DataStores/DB2LoadInfo.h");
    auto const stores = readSource(core, "src/server/game/DataStores/DB2Stores.cpp");
    auto const statements = readSource(core, "src/server/database/Database/Implementation/HotfixDatabase.cpp");
    auto const header = readSource(core, "src/server/game/DataStores/DB2Stores.h");
    if (!QRegularExpression("Valid\\s*=\\s*1").match(header).hasMatch()
        || !QRegularExpression("RecordRemoved\\s*=\\s*2").match(header).hasMatch()
        || !stores.contains("hotfix_blob"))
      throw std::runtime_error("The selected core has an unsupported hotfix protocol.");

    LightingSqlOutput output;
    output.result.clientBuild = build;
    output.result.records = static_cast<std::uint32_t>(count);
    QString body, expected;
    QStringList installed;
    QStringList additions;
    std::set<QString> requiredTables{"hotfix_data"};
    QTextStream sql(&body);
    std::uint32_t unique = options.firstUniqueId;
    for (auto const& table : tables)
    {
      if (table.operations.empty()) continue;
      auto const target = targetFor(table, metadata, loadInfos, stores, statements);
      requiredTables.insert(target.sqlTable.isEmpty() ? "hotfix_blob" : target.sqlTable);
      auto const tableName = QString::fromStdString(table.name);
      output.result.tables.push_back(tableName);
      if (target.sqlTable.isEmpty()) output.result.blobTables.push_back(tableName);
      sql << "    -- " << tableName << ".db2 TableHash " << hex(table.tableHash)
          << ", LayoutHash " << hex(table.layoutHash) << ", client build " << build << "\n";
      auto const idColumn = std::find_if(table.data.columns.begin(), table.data.columns.end(), [](auto const& column) { return column.id; }) - table.data.columns.begin();
      for (auto const& [id, operation] : table.operations)
      {
        if (!id || id > std::numeric_limits<std::int32_t>::max()) throw std::runtime_error("Lighting record ID exceeds the hotfix signed range.");
        if (operation != "add" && operation != "update" && operation != "delete") throw std::runtime_error("Invalid lighting operation.");
        int const status = operation == "delete" ? 2 : 1;
        auto const recordKey = "`TableHash` = " + hex(table.tableHash) + " AND `RecordId` = " + QString::number(id);
        if (operation == "add")
        {
          auto const payloadExists = target.sqlTable.isEmpty()
            ? "EXISTS (SELECT 1 FROM `hotfix_blob` WHERE " + recordKey + ')'
            : "EXISTS (SELECT 1 FROM " + identifier(target.sqlTable) + " WHERE `ID` = " + QString::number(id) + ')';
          additions << '(' + payloadExists + " OR EXISTS (SELECT 1 FROM `hotfix_data` old WHERE old.`TableHash` = "
            + hex(table.tableHash) + " AND old.`RecordId` = " + QString::number(id) + " AND old.`Status` = 1"
            + " AND NOT EXISTS (SELECT 1 FROM `hotfix_data` newer WHERE newer.`TableHash` = old.`TableHash`"
            + " AND newer.`RecordId` = old.`RecordId` AND newer.`Id` > old.`Id`)))";
        }
        auto const own = '(' + recordKey + " AND `UniqueId` = " + QString::number(unique)
          + " AND `Status` = " + QString::number(status) + ')';
        if (!expected.isEmpty()) expected += " OR ";
        expected += own;
        sql << "    -- " << QString::fromStdString(operation) << ' ' << tableName << ' ' << id << "\n";
        if (!target.sqlTable.isEmpty())
          sql << "    DELETE FROM " << identifier(target.sqlTable) << " WHERE `ID` = " << id << " AND `VerifiedBuild` <= 0;\n";
        else
          sql << "    DELETE FROM `hotfix_blob` WHERE " << recordKey << ";\n";
        if (status == 1)
        {
          auto const row = std::find_if(table.data.rows.begin(), table.data.rows.end(), [&](auto const& entry)
          {
            return dbc::CellToString(entry.cells.at(idColumn)) == std::to_string(id);
          });
          if (row == table.data.rows.end()) throw std::runtime_error("Missing effective lighting row " + table.name + " " + std::to_string(id));
          if (!target.sqlTable.isEmpty())
          {
            QStringList columns, values, matches;
            for (auto const& field : target.fields)
            {
              columns << identifier(field.sqlName);
              values << sqlValue(row->cells.at(field.column), field);
              auto const comparison = field.type == "FT_FLOAT" ? "CAST(" + values.back() + " AS FLOAT)" : values.back();
              matches << (bits(field.type) ? identifier(field.sqlName) + " <=> " + comparison
                : "CAST(" + identifier(field.sqlName) + " AS BINARY) <=> CAST(" + comparison + " AS BINARY)");
            }
            columns << "`VerifiedBuild`";
            values << "0";
            sql << "    INSERT INTO " << identifier(target.sqlTable) << " (" << columns.join(", ") << ") VALUES (" << values.join(", ") << ");\n";
            installed << "((SELECT COUNT(*) FROM " + identifier(target.sqlTable) + " WHERE `ID` = " + QString::number(id)
              + " AND `VerifiedBuild` <= 0) = 1 AND EXISTS (SELECT 1 FROM " + identifier(target.sqlTable)
              + " WHERE `VerifiedBuild` = 0 AND " + matches.join(" AND ") + "))";
          }
          else
          {
            for (std::size_t column = 0; column < table.data.columns.size(); ++column)
            {
              auto text = QString::fromStdString(dbc::CellToString(row->cells.at(column)));
              text.replace('\n', "\\n"); text.replace('\r', "\\r");
              sql << "    -- " << QString::fromStdString(table.data.columns[column].name) << " = " << text << "\n";
            }
            auto const bytes = wireRow(*row, target).toHex();
            sql << "    INSERT INTO `hotfix_blob` (`TableHash`, `RecordId`, `locale`, `Blob`, `VerifiedBuild`) VALUES\n";
            QStringList locales{"enUS", "koKR", "frFR", "deDE", "zhCN", "zhTW", "esES", "esMX", "ruRU", "ptBR", "itIT"};
            for (int locale = 0; locale < locales.size(); ++locale)
              sql << "      (" << hex(table.tableHash) << ", " << id << ", '" << locales[locale] << "', 0x" << bytes
                  << ", 0)" << (locale + 1 == locales.size() ? ";\n" : ",\n");
            installed << "((SELECT COUNT(*) FROM `hotfix_blob` WHERE " + recordKey + ") = " + QString::number(locales.size())
              + " AND (SELECT COUNT(*) FROM `hotfix_blob` WHERE " + recordKey + " AND `Blob` = 0x" + QString::fromLatin1(bytes)
              + " AND `VerifiedBuild` = 0 AND CAST(`locale` AS BINARY) IN ('" + locales.join("', '") + "')) = " + QString::number(locales.size()) + ')';
          }
        }
        else if (target.sqlTable.isEmpty())
          installed << "NOT EXISTS (SELECT 1 FROM `hotfix_blob` WHERE " + recordKey + ')';
        else
          installed << "NOT EXISTS (SELECT 1 FROM " + identifier(target.sqlTable) + " WHERE `ID` = " + QString::number(id) + " AND `VerifiedBuild` <= 0)";
        sql << "    DELETE FROM `hotfix_data` WHERE `Id` = " << options.pushId << " AND " << recordKey << ";\n"
            << "    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`) VALUES ("
            << options.pushId << ", " << unique++ << ", " << hex(table.tableHash) << ", " << id << ", " << status << ", " << build << ");\n";
      }
    }
    sql.flush();

    QString text;
    QTextStream final(&text);
    auto const procedure = "noggit_lighting_" + QString::number(options.pushId);
    QStringList engines;
    for (auto const& table : requiredTables) engines << '\'' + table + '\'';
    final << "-- Noggit saved lighting overlay. Target database: TrinityCore hotfixes.\n"
          << "-- Client build " << build << ". Review the complete rows and reserve the IDs before application.\n"
          << "-- Reserved Unique IDs " << options.firstUniqueId << ".." << options.lastUniqueId
          << "; this package uses " << options.firstUniqueId << ".." << lastUnique << ".\n"
          << "-- Requires matching core/client DB2 layouts and CREATE ROUTINE permission. Stop hotfix writers; run without --force.\n"
          << "-- Custom typed rows use VerifiedBuild=0, which TrinityCore loads after verified rows.\n"
          << "-- Status 1 publishes a complete row. Status 2 removes a row from the client.\n"
          << "-- Blob tables: " << output.result.blobTables.join(", ") << ". Nonlocalized records are supplied for all supported locales.\n"
          << "-- Reapplying an identical package is allowed. Changed values require newly reserved IDs for client cache invalidation.\n"
          << "DROP PROCEDURE IF EXISTS " << identifier(procedure) << ";\nDELIMITER $$\nCREATE PROCEDURE " << identifier(procedure) << "()\nBEGIN\n"
          << "    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;\n"
          << "    IF (SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME IN ("
          << engines.join(", ") << ") AND ENGINE = 'InnoDB') <> " << requiredTables.size() << " THEN\n"
          << "      SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Required hotfix tables must exist and use InnoDB';\n    END IF;\n"
          << "    START TRANSACTION;\n"
          << "    IF EXISTS (SELECT 1 FROM `hotfix_data` WHERE (`Id` = " << options.pushId
          << " OR `UniqueId` BETWEEN " << options.firstUniqueId << " AND " << lastUnique
          << ") AND NOT (`Id` = " << options.pushId << " AND (" << expected << "))) THEN\n"
          << "      SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Noggit hotfix Push ID or Unique ID range is already used';\n    END IF;\n"
          << "    IF NOT EXISTS (SELECT 1 FROM `hotfix_data` WHERE `Id` = " << options.pushId
          << ") AND EXISTS (SELECT 1 FROM `hotfix_data` WHERE `Id` >= " << options.pushId << ") THEN\n"
          << "      SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Reserve a new Push ID above existing pushes';\n    END IF;\n"
          << "    IF EXISTS (SELECT 1 FROM `hotfix_data` WHERE `Id` = " << options.pushId
          << ") AND NOT ((SELECT COUNT(*) FROM `hotfix_data` WHERE `Id` = " << options.pushId << ") = " << count
          << " AND " << installed.join(" AND ") << ") THEN\n"
          << "      SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Changed lighting package requires new reserved hotfix IDs';\n    END IF;\n"
          << "    IF EXISTS (SELECT 1 FROM `hotfix_data` WHERE `Id` > " << options.pushId << " AND (";
    QStringList keys;
    for (auto const& table : tables)
      for (auto const& [id, unused] : table.operations)
        keys << "(`TableHash` = " + hex(table.tableHash) + " AND `RecordId` = " + QString::number(id) + ')';
    final << keys.join(" OR ") << ")) THEN\n"
          << "      SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'A newer push supersedes these lighting rows';\n    END IF;\n";
    if (!additions.empty())
      final << "    IF NOT EXISTS (SELECT 1 FROM `hotfix_data` WHERE `Id` = " << options.pushId << ") AND ("
            << additions.join(" OR ") << ") THEN\n"
            << "      SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'New lighting Record ID already exists; reserve or remap Record IDs';\n    END IF;\n";
    final << body << "    COMMIT;\nEND$$\nDELIMITER ;\nCALL " << identifier(procedure) << "();\nDROP PROCEDURE " << identifier(procedure) << ";\n";
    final.flush();
    output.sql = text.toUtf8();
    return output;
  }
}
