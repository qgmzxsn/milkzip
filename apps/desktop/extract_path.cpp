#include "extract_path.hpp"

#include <QDir>
#include <QMap>
#include <QFileInfo>
#include <QRegularExpression>

namespace {
constexpr int kMaxComponent = 80;
constexpr int kMaxPath = 240;

bool endsWith(const QString &text, const QString &suffix) {
  return text.size() > suffix.size() && text.endsWith(suffix, Qt::CaseInsensitive);
}

}

QString stripArchiveSuffix(QString name) {
  static const QRegularExpression split("(?i)(?:[.](?:[0-9]{3,4}|[r-z][0-9]{2})$|[.]part[0-9]+(?=[.]rar$))");
  static const QStringList suffixes = {
      ".pdf", ".删", ".bak", ".dat", ".bin", ".exe", ".sfx", ".zipsc", ".txt", ".zipx",
      QStringLiteral(".tar.gz"), QStringLiteral(".tar.bz2"), QStringLiteral(".tar.xz"),
      QStringLiteral(".tar.zst"), QStringLiteral(".tbz2"), QStringLiteral(".tgz"),
      QStringLiteral(".tbz"), QStringLiteral(".txz"), QStringLiteral(".tzst"),
      QStringLiteral(".zip"), QStringLiteral(".7z"), QStringLiteral(".tar"),
      QStringLiteral(".rar"), QStringLiteral(".mp4"), QStringLiteral(".m4v"),
      QStringLiteral(".mov"), QStringLiteral(".jpg"), QStringLiteral(".jpeg"),
      QStringLiteral(".png"), QStringLiteral(".gif"), QStringLiteral(".bmp"),
      QStringLiteral(".webp"), QStringLiteral(".mkv"), QStringLiteral(".avi"),
      QStringLiteral(".webm"), QStringLiteral(".gz"), QStringLiteral(".bz2"),
      QStringLiteral(".xz"), QStringLiteral(".zst"), QStringLiteral(".zstd"),
      QStringLiteral(".lz4"), QStringLiteral(".lzma"), QStringLiteral(".z"),
      QStringLiteral(".cab"), QStringLiteral(".iso"), QStringLiteral(".udf"),
      QStringLiteral(".wim"), QStringLiteral(".swm"), QStringLiteral(".arj"),
      QStringLiteral(".lzh"), QStringLiteral(".lha"), QStringLiteral(".cpio"),
      QStringLiteral(".ar"), QStringLiteral(".deb"), QStringLiteral(".rpm"),
      QStringLiteral(".dmg"), QStringLiteral(".xar")};
  bool stripped = true;
  while (stripped) {
    const auto previous = name.size();
    name.remove(split);
    stripped = name.size() != previous;
    for (const QString &suffix : suffixes) {
      if (!endsWith(name, suffix)) continue;
      name.chop(suffix.size());
      // A stream compressor wraps a single file. Keep its payload extension.
      if ((suffix == ".gz" || suffix == ".xz" || suffix == ".bz2" || suffix == ".zst") &&
          endsWith(name, ".txt")) return name;
      stripped = true;
      break;
    }
  }
  return name;
}

// Match the whole basename, including the outer disguise. In particular,
// never mix x.001.bak with x.001 or x.part01.rar with x.part1.rar.
QStringList collectSourceVolumePaths(const QString &archivePath) {
  const QFileInfo source(archivePath);
  if (!source.isFile()) return {};
  const QStringList single{source.absoluteFilePath()};
  if (source.isSymLink()) return single;
  static const QRegularExpression pattern(
      "(?i)^(.+?)(?:[.]part([0-9]+)[.]rar|[.]([0-9]{3,4})|[.](zip|z[0-9]{2})|[.](rar|[r-y][0-9]{2}))"
      "((?:[.](?:pdf|删|bak|dat|bin|txt|exe|sfx|zipsc|zipx|mp4|m4v|mov|jpe?g|png|gif|bmp|webp|mkv|avi|webm))*)$");
  const auto key = pattern.match(source.fileName());
  if (!key.hasMatch()) return single;
  const int family = key.captured(2).size() ? 2 : key.captured(3).size() ? 3 :
                     key.captured(4).size() ? 4 : 5;
  const QString digits = key.captured(family);
  const auto width = digits.startsWith('0') || family == 3 ? digits.size() : 1;
  QMap<int, QString> parts;
  const auto files = source.dir().entryInfoList(QDir::Files | QDir::Hidden | QDir::NoSymLinks);
  for (const auto &file : files) {
    const auto match = pattern.match(file.fileName());
    if (!match.hasMatch() || match.captured(family).isEmpty() ||
        match.captured(1).compare(key.captured(1), Qt::CaseInsensitive) ||
        match.captured(6).compare(key.captured(6), Qt::CaseInsensitive)) continue;
    const QString token = match.captured(family).toLower();
    int index = 0;
    if (family <= 3) {
      index = token.toInt();
      if (!index || token != QString::number(index).rightJustified(width, '0')) continue;
      --index;
    } else if (family == 4 && token != "zip") {
      index = token.mid(1).toInt();
      if (!index) continue;
    } else if (family == 5 && token != "rar") {
      index = 1 + (token.front().unicode() - 'r') * 100 + token.mid(1).toInt();
    }
    if (parts.contains(index)) return single;
    parts.insert(index, file.absoluteFilePath());
  }
  // A gap may indicate unrelated numbered files. Only follow a contiguous set.
  QStringList paths;
  for (int i = 0; parts.contains(i); ++i) paths.append(parts.value(i));
  return paths.contains(source.absoluteFilePath()) ? paths : single;
}

namespace {
bool reservedDeviceName(const QString &name) {
  QString stem = name;
  const int dot = stem.indexOf(QLatin1Char('.'));
  if (dot > 0) stem = stem.left(dot);
  stem = stem.toUpper();
  const QStringList reserved = {
      QStringLiteral("CON"), QStringLiteral("PRN"), QStringLiteral("AUX"), QStringLiteral("NUL"),
      QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
      QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
      QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
      QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
      QStringLiteral("LPT8"), QStringLiteral("LPT9")};
  return reserved.contains(stem);
}

QString shortName() { return QStringLiteral("解压文件"); }

QString parentOf(const QString &path) {
  const QFileInfo info(path);
  const QString parent = info.dir().absolutePath();
  return parent.isEmpty() ? QDir::rootPath() : parent;
}
}

QString sanitizeFolderComponent(const QString &original) {
  QString name = stripArchiveSuffix(original.trimmed());
  const QString illegal = QStringLiteral("\\/:*?\"<>|");
  for (QChar &ch : name) {
    if (ch.unicode() < 32 || illegal.contains(ch)) ch = QLatin1Char('_');
  }
  while (!name.isEmpty() && (name.back() == QLatin1Char(' ') || name.back() == QLatin1Char('.')))
    name.chop(1);
  while (!name.isEmpty() && (name.front() == QLatin1Char(' ') || name.front() == QLatin1Char('.')))
    name.remove(0, 1);
  if (name.size() > kMaxComponent) name = name.left(kMaxComponent);
  while (!name.isEmpty() && (name.back() == QLatin1Char(' ') || name.back() == QLatin1Char('.')))
    name.chop(1);
  if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..") ||
      reservedDeviceName(name)) {
    return shortName();
  }
  return name;
}

QString suggestedExtractDirectory(const QString &archivePath) {
  const QFileInfo archive(archivePath);
  const QString parent = archive.absolutePath();
  QString full = QDir(parent).filePath(sanitizeFolderComponent(archive.fileName()));
  const QString archiveAbs = archive.absoluteFilePath();
  if (full.size() > kMaxPath ||
      QFileInfo(full).absoluteFilePath().compare(archiveAbs, Qt::CaseInsensitive) == 0) {
    full = QDir(parent).filePath(shortName());
  }
  return QDir::cleanPath(full);
}

QString normalizeExtractDirectory(const QString &requested, const QString &archivePath) {
  const QString path = QDir::cleanPath(QDir::fromNativeSeparators(requested.trimmed()));
  if (path.isEmpty() || !QDir::isAbsolutePath(path)) return suggestedExtractDirectory(archivePath);
  const QFileInfo info(path);
  const QString archiveAbs = QFileInfo(archivePath).absoluteFilePath();
  if (info.exists() && info.isDir() && info.absoluteFilePath().size() <= kMaxPath &&
      info.absoluteFilePath().compare(archiveAbs, Qt::CaseInsensitive) != 0) {
    return info.absoluteFilePath();
  }
  const QString parent = parentOf(path);
  QString full = QDir(parent).filePath(sanitizeFolderComponent(info.fileName()));
  if (full.size() > kMaxPath ||
      QFileInfo(full).absoluteFilePath().compare(archiveAbs, Qt::CaseInsensitive) == 0) {
    full = QDir(parent).filePath(shortName());
  }
  return QDir::cleanPath(full);
}

QString existingDirectoryForDialog(const QString &suggested) {
  const QFileInfo info(QDir::fromNativeSeparators(suggested));
  if (info.exists() && info.isDir()) return info.absoluteFilePath();
  const QString parent = info.isFile() ? info.absolutePath() : info.dir().absolutePath();
  if (QFileInfo(parent).isDir()) return parent;
  if (QFileInfo(QDir::homePath()).isDir()) return QDir::homePath();
  return QDir::currentPath();
}
