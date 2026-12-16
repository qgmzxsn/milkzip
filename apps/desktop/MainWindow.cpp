#include "MainWindow.hpp"
#include "extract_path.hpp"
#include "password_book.hpp"
#include "archiver.h"

#include <QAbstractTableModel>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCollator>
#include <QComboBox>
#include <QFile>
#include <QFormLayout>
#include <QPainter>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionButton>
#include <QCloseEvent>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QStatusBar>
#include <QTableView>
#include <QTimer>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <exception>
#include <functional>
#include <cstring>

#include <QDesktopServices>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QShortcut>
#include <QRegularExpression>

namespace {
QIcon commandIcon(const QString &name) {
  QPixmap pix(48, 48);
  pix.setDevicePixelRatio(2);
  pix.fill(Qt::transparent);
  QPainter p(&pix);
  p.setRenderHint(QPainter::Antialiasing);
  const QColor blue("#2563EB");
  p.setPen(QPen(name == "extractButton" ? QColor(Qt::white) : blue, 1.8,
                Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  auto line = [&](QPolygonF points) { p.drawPolyline(points); };
  if (name == "dir" || name == "openButton") {
    p.setBrush(QColor("#DBEAFE"));
    p.drawPolygon(QPolygonF{{2,5},{9,5},{12,8},{22,8},{22,20},{2,20}});
    p.drawLine(3,11,21,11);
  } else if (name == "package") {
    p.setBrush(QColor("#FEF3C7"));
    p.setPen(QPen(QColor("#D97706"), 1.8));
    p.drawRoundedRect(3,4,18,16,3,3);
    p.drawLine(3,9,21,9);
    p.setPen(QPen(blue,3));
    p.drawLine(12,5,12,14);
  } else if (name == "file") {
    line({{15,3},{5,3},{5,21},{19,21},{19,7},{15,3},{15,8},{19,8}});
    p.drawLine(9,13,15,13);
    p.drawLine(9,17,13,17);
  } else if (name == "media") {
    p.setPen(QPen(QColor("#15803D"),1.8));
    p.drawRoundedRect(2,4,20,16,3,3);
    line({{3,17},{9,11},{16,19}});
    p.drawEllipse(14,8,3,3);
  } else if (name == "addButton") {
    p.drawRoundedRect(3,3,18,18,4,4);
    p.drawLine(7,12,17,12);
    p.drawLine(12,7,12,17);
  } else if (name == "extractButton") {
    line({{3,15},{3,20},{21,20},{21,15}});
    p.drawLine(12,3,12,15);
    line({{7,10},{12,15},{17,10}});
  } else if (name == "quickExtractButton") {
    p.setBrush(QColor("#DBEAFE"));
    p.drawPolygon(QPolygonF{{14,2},{4,14},{11,14},{10,22},{20,10},{13,10}});
  } else if (name == "passwordButton") {
    p.drawRoundedRect(4,10,16,11,3,3);
    p.drawArc(7,2,10,16,0,180*16);
    p.drawLine(12,14,12,17);
  } else {
    p.drawEllipse(3,3,18,18);
    if (name == "testButton") line({{7,12},{11,16},{17,9}});
    else { p.drawPoint(12,8); p.drawLine(12,12,12,16); }
  }
  return QIcon(pix);
}

QIcon entryIcon(const QString &name, bool archive) {
  static const auto media = commandIcon("media");
  static const auto package = commandIcon("package");
  static const auto file = commandIcon("file");
  static const QRegularExpression image("(?i)[.](mp4|mov|m4v|jpe?g|png|webp|gif|bmp|avi|mkv|webm)$");
  static const QRegularExpression disguised("(?i)[.](zip|rar|7z|[0-9]{3,4}|[r-z][0-9]{2})[.]");
  if (disguised.match(name).hasMatch()) return package;
  if (image.match(name).hasMatch()) return media;
  return archive ? package : file;
}
}

struct DesktopSecret {
  QByteArray bytes;
  ~DesktopSecret() {
    volatile char *data = bytes.data();
    for (qsizetype i = 0; i < bytes.size(); ++i) data[i] = 0;
  }
};
struct ArchiveSession {
  ArchiverArchive *handle = nullptr;
  std::shared_ptr<DesktopSecret> secret;
  ~ArchiveSession() { archiver_close(handle); }
};
struct DesktopWorkState {
  std::atomic<bool> cancel{false};
  std::atomic<uint64_t> completed{0};
  std::atomic<uint64_t> total{0};
};
struct ArchiveRow {
  QString name;
  QString path;
  uint64_t size = 0;
  uint64_t packed = 0;
  qint64 modified = -1;
  bool directory = false;
  bool symlink = false;
  bool parent = false;
  bool archive = false;
  QIcon icon;
  bool hasPacked = false;
};

class ArchiveModel final : public QAbstractTableModel {
 public:
  explicit ArchiveModel(QObject *parent) : QAbstractTableModel(parent) {
    // data() runs for every visible cell on every repaint. Keep the
    // style lookups and locale out of that path.

    dirIcon_ = commandIcon("dir");
    upIcon_ = QApplication::style()->standardIcon(QStyle::SP_ArrowUp);
  }
  int rowCount(const QModelIndex &parent = {}) const override {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
  }
  int columnCount(const QModelIndex &parent = {}) const override {
    return parent.isValid() ? 0 : 4;
  }
  QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
    if (orientation == Qt::Horizontal && role == Qt::DisplayRole) {
      if (section == 0) return QStringLiteral("名称");
      if (section == 1) return QStringLiteral("大小");
      if (section == 2) return QStringLiteral("压缩后大小");
      if (section == 3) return QStringLiteral("修改时间");
    }
    return QAbstractTableModel::headerData(section, orientation, role);
  }
  QVariant data(const QModelIndex &index, int role) const override {
    if (!index.isValid() || index.row() >= rows_.size()) return {};
    const auto &row = rows_[index.row()];
    if (role == Qt::TextAlignmentRole && (index.column() == 1 || index.column() == 2))
      return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
    if (role == Qt::ToolTipRole) return row.path;
    if (role == Qt::DecorationRole && index.column() == 0)
      return row.parent ? upIcon_ : row.directory ? dirIcon_ : row.icon;
    if (role != Qt::DisplayRole) return {};
    if (index.column() == 0) return row.name;
    if (index.column() == 1) {
      if (row.parent || row.directory) return {};
      return locale_.formattedDataSize(row.size);
    }
    if (index.column() == 2) {
      if (!row.hasPacked) return {};
      return locale_.formattedDataSize(row.packed);
    }
    if (row.modified < 0) return {};
    const auto cached = modifiedText_.constFind(row.modified);
    if (cached != modifiedText_.constEnd()) return cached.value();
    const QString text =
        locale_.toString(QDateTime::fromSecsSinceEpoch(row.modified), QLocale::ShortFormat);
    modifiedText_.insert(row.modified, text);
    return text;
  }
  const ArchiveRow *rowAt(int row) const {
    if (row < 0 || row >= rows_.size()) return nullptr;
    return &rows_[row];
  }
  void setRows(QVector<ArchiveRow> rows) {
    beginResetModel();
    modifiedText_.clear();
    for (auto &entry : rows)
      if (!entry.directory) entry.icon = entryIcon(entry.name, entry.archive);
    rows_ = std::move(rows);
    sortRows(rows_);
    all_ = rows_;
    endResetModel();
  }
  void filter(const QString &text) {
    beginResetModel();
    rows_.clear();
    for (const auto &entry : std::as_const(all_))
      if (entry.name.contains(text, Qt::CaseInsensitive)) rows_.append(entry);
    endResetModel();
  }
  void sort(int column, Qt::SortOrder order) override {
    beginResetModel();
    sortColumn_ = column;
    sortOrder_ = order;
    sortRows(all_);
    if (rows_.size() == all_.size()) rows_ = all_;
    else sortRows(rows_);
    endResetModel();
  }
  uint64_t totalSize() const {
    uint64_t total = 0;
    for (const auto &row : rows_)
      if (!row.parent && !row.directory) total += row.size;
    return total;
  }
 private:
  QVector<ArchiveRow> all_;
  QIcon dirIcon_;
  QIcon upIcon_;
  QLocale locale_;
  mutable QHash<qint64, QString> modifiedText_;
  int sortColumn_ = 0;
  Qt::SortOrder sortOrder_ = Qt::AscendingOrder;
  void sortRows(QVector<ArchiveRow> &items) {
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::stable_sort(items.begin(), items.end(), [&](const ArchiveRow &a, const ArchiveRow &b) {
      if (a.parent != b.parent) return a.parent;
      if (a.directory != b.directory) return a.directory;
      int compare = 0;
      if (sortColumn_ == 1) compare = (a.size > b.size) - (a.size < b.size);
      else if (sortColumn_ == 2) compare = (a.packed > b.packed) - (a.packed < b.packed);
      else if (sortColumn_ == 3) compare = (a.modified > b.modified) - (a.modified < b.modified);
      else compare = collator.compare(a.name, b.name);
      return sortOrder_ == Qt::AscendingOrder ? compare < 0 : compare > 0;
    });
  }
  QVector<ArchiveRow> rows_;
};

namespace {
void chineseButtons(QDialogButtonBox *buttons) {
  for (const auto &pair : {std::make_pair(QDialogButtonBox::Ok, "确定"),
      std::make_pair(QDialogButtonBox::Cancel, "取消"), std::make_pair(QDialogButtonBox::Save, "保存"),
      std::make_pair(QDialogButtonBox::Close, "关闭")})
    if (auto *button = buttons->button(pair.first)) button->setText(QString::fromUtf8(pair.second));
}

bool savePassword(const QByteArray &secret) {
  QVector<QByteArray> book = PasswordBook::load();
  bool exists = book.contains(secret);
  if (!exists) book.append(secret);
  const bool ok = exists || PasswordBook::store(book);
  for (auto &item : book) {
    volatile char *data = item.data();
    for (qsizetype i = 0; i < item.size(); ++i) data[i] = 0;
  }
  return ok;
}

int reportProgress(uint64_t completed, uint64_t total, void *user) {
  auto *state = static_cast<DesktopWorkState *>(user);
  state->completed.store(completed, std::memory_order_relaxed);
  state->total.store(total, std::memory_order_relaxed);
  return state->cancel.load(std::memory_order_relaxed) ? 1 : 0;
}

// This hint only controls the icon. The engine probes every selected file by content.
bool hasArchiveIconSuffix(const QString &name) {
  const QString lower = name.toLower();
  static const QStringList suffixes = {
      QStringLiteral(".zip"), QStringLiteral(".7z"), QStringLiteral(".tar"),
      QStringLiteral(".tgz"), QStringLiteral(".tar.gz"), QStringLiteral(".tbz"),
      QStringLiteral(".tbz2"), QStringLiteral(".tar.bz2"), QStringLiteral(".txz"),
      QStringLiteral(".tar.xz"), QStringLiteral(".tzst"), QStringLiteral(".tar.zst"),
      QStringLiteral(".rar"), QStringLiteral(".mp4"), QStringLiteral(".m4v"),
      QStringLiteral(".mov"), QStringLiteral(".jpg"), QStringLiteral(".jpeg"),
      QStringLiteral(".png"), QStringLiteral(".gif"), QStringLiteral(".bmp"),
      QStringLiteral(".webp"), QStringLiteral(".avi"), QStringLiteral(".mkv"),
      QStringLiteral(".webm"), QStringLiteral(".exe"), QStringLiteral(".sfx"),
      QStringLiteral(".zipsc"), QStringLiteral(".gz"), QStringLiteral(".bz2"),
      QStringLiteral(".xz"), QStringLiteral(".zst"), QStringLiteral(".zstd"),
      QStringLiteral(".lz4"), QStringLiteral(".lzma"), QStringLiteral(".z"),
      QStringLiteral(".cab"), QStringLiteral(".iso"), QStringLiteral(".udf"),
      QStringLiteral(".wim"), QStringLiteral(".swm"), QStringLiteral(".arj"),
      QStringLiteral(".lzh"), QStringLiteral(".lha"), QStringLiteral(".cpio"),
      QStringLiteral(".ar"), QStringLiteral(".deb"), QStringLiteral(".rpm"),
      QStringLiteral(".dmg"), QStringLiteral(".xar")};
  for (const auto &suffix : suffixes)
    if (lower.endsWith(suffix)) return true;
  if (lower.endsWith(".zipx") || lower.endsWith(".zip.删")) return true;
  const int dot = lower.lastIndexOf(QLatin1Char('.'));
  if (dot < 0) return false;
  const QString ext = lower.mid(dot + 1);
  if (ext.size() >= 2 && ext.size() <= 4) {
    bool digits = true;
    for (const QChar ch : ext) digits = digits && ch.isDigit();
    if (digits) return true;
  }
  if (ext.size() == 3 && (ext[0] == QLatin1Char('z') || ext[0] == QLatin1Char('r')) &&
      ext[1].isDigit() && ext[2].isDigit())
    return true;
  return lower.contains(QStringLiteral(".part")) && lower.endsWith(QStringLiteral(".rar"));
}

QString errorText(int code, const QString &detail) {
  switch (code) {
    case ARCHIVER_ERR_PATH:
      return QStringLiteral("已停止：压缩包或输出路径包含不安全的路径或链接。");
    case ARCHIVER_ERR_MISSING_VOLUME:
      if (detail.contains(QStringLiteral("ambiguous volume names")))
        return QStringLiteral("发现多组可能匹配的分卷。请把同一组文件单独放到一个文件夹后重试。");
      return QStringLiteral("缺少分卷。%1").arg(detail);
    case ARCHIVER_ERR_NEED_CHOICE:
      return QStringLiteral("这一层有多个压缩包，需要先选择一个。\n%1").arg(detail);
    case ARCHIVER_ERR_LIMIT:
      return QStringLiteral("已达到嵌套解压上限。%1").arg(detail);
    case ARCHIVER_ERR_UNSUPPORTED:
      if (detail.contains(QStringLiteral("more data")))
        return QStringLiteral("压缩包展开后的大小超过本版本的 64 GiB 上限。");
      if (detail.contains(QStringLiteral("too many entries")))
        return QStringLiteral("压缩包包含超过 100 万个文件条目，暂时无法打开。");
      if (detail.contains(QStringLiteral("no archive")))
        return QStringLiteral("未在这个文件中识别到支持的压缩包。");
      return detail.contains(QStringLiteral("symlink"))
                 ? QStringLiteral("这个压缩包包含当前 Windows 版不支持创建的符号链接。")
                 : QStringLiteral("打不开这个文件。");
    case ARCHIVER_ERR_ENGINE:
      return QStringLiteral("无法加载解压引擎。请完整解压程序包，保留程序旁的所有文件后重试。");
    case ARCHIVER_ERR_IO:
      return detail.contains(QStringLiteral("already exists"))
                 ? QStringLiteral("输出位置已有同名文件，原文件已保留。请选择一个空文件夹后重试。")
                 : QStringLiteral("无法读取或写入文件。请检查文件是否可读、输出位置是否可写，以及磁盘空间。");
    case ARCHIVER_ERR_FORMAT:
      return QStringLiteral("无法完整读取这个压缩包。文件可能损坏、不完整，或与扩展名不符。");
    case ARCHIVER_ERR_PARTIAL:
      return QStringLiteral("部分解压完成。其他可解开的包已继续处理。点击“显示详情”查看未解开的分支。");
    case ARCHIVER_ERR_PASSWORD:
      return QStringLiteral("密码不对。");
    default:
      return QStringLiteral("操作失败，请重新选择文件后再试。");
  }
}

struct OpenResult {
  ArchiverResult code = ARCHIVER_OK;
  QString detail;
  std::shared_ptr<ArchiveSession> session;
  QVector<ArchiveRow> rows;
  uint64_t total = 0;
  int matched = -1;
};
struct ExtractResult {
  QFileInfoList sources;
  bool numeric = false;
  bool passwordSaveFailed = false;
  ArchiverResult code = ARCHIVER_OK;
  QString detail;
};

void wipeList(QVector<QByteArray> &items) {
  for (QByteArray &item : items) {
    volatile char *data = item.data();
    for (qsizetype i = 0; i < item.size(); ++i) data[i] = 0;
    item.clear();
  }
  items.clear();
}
}

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
  setWindowTitle(QStringLiteral("MilkZip"));
  resize(1080, 680);
  menuBar()->setNativeMenuBar(false);
  setStyleSheet(QStringLiteral(R"(
    QWidget { color:#0F172A; font-size:13px }
    QMainWindow,QStatusBar {background:#F4F6FA}
    QDialog,QMenuBar,QMenu,QToolBar,QListWidget,QComboBox QAbstractItemView {background:white}
    QMenu::item:selected,QMenuBar::item:selected {background:#E0ECFF;color:#1E3A8A}
    QToolBar {border:0;border-bottom:1px solid #E2E8F0;spacing:4px;padding:7px 10px}
    QPushButton {background:white;border:1px solid #E2E8F0;border-radius:8px;padding:6px 10px}
    QToolBar QPushButton {border:0;padding:9px 12px;font-weight:600}
    #sidebar {background:#F8FAFC;border-right:1px solid #E2E8F0}
    #sidebar QPushButton {background:transparent;border:0;text-align:left;padding:6px}
    #sidebar QPushButton:hover,QPushButton:hover {background:#EFF6FF;color:#1D4ED8}
    #sidebar QPushButton:pressed,QPushButton:pressed {background:#DBEAFE}
    QPushButton:disabled,QComboBox:disabled {color:#94A3B8;background:#F1F5F9}
    #extractButton:enabled,QPushButton#extractOk:enabled,QPushButton#passwordOk:enabled {background:#2563EB;color:white}
    #extractButton:enabled:hover,#extractOk:hover,#passwordOk:hover {background:#1D4ED8}
    #extractButton:enabled:pressed {background:#1E40AF}
    QLineEdit,QSpinBox,QComboBox,QListWidget {background:white;border:1px solid #CBD5E1;border-radius:6px;padding:6px 8px;selection-background-color:#2563EB;selection-color:white}
    QTableView::item {padding:0 5px}
    QLineEdit:focus,QComboBox:focus {border-color:#2563EB}
    QTableView {background:white;alternate-background-color:#F8FAFC;border:1px solid #E2E8F0;selection-background-color:#E0ECFF;selection-color:#1E3A8A}
    QTableView::item:hover {background:#E0ECFF;color:#1E3A8A}
    QHeaderView::section {background:white;color:#475569;border:0;border-bottom:1px solid #E2E8F0;padding:9px;font-weight:600}
    #banner {background:#EFF6FF;border-radius:8px}
    #banner QPushButton {color:#1D4ED8}
    #card {background:white;border:1px solid #E2E8F0;border-radius:10px}
    QLabel[heading="true"] {font-weight:600;color:#475569;padding:5px}
    QStatusBar::item {border:0}
  )"));
  setMinimumSize(640, 400);
  setAcceptDrops(true);

  auto *fileMenu = menuBar()->addMenu(QStringLiteral("文件"));
  auto *openAction = fileMenu->addAction(QStringLiteral("打开…"));
  openAction->setShortcut(QKeySequence::Open);
  connect(openAction, &QAction::triggered, this, &MainWindow::chooseArchive);
  connect(fileMenu->addAction(QStringLiteral("添加…")), &QAction::triggered, this, &MainWindow::addFiles);
  connect(fileMenu->addAction(QStringLiteral("解压…")), &QAction::triggered, this, [this] {
    extractButton_->click();
  });
  connect(fileMenu->addAction(QStringLiteral("测试")), &QAction::triggered, this, &MainWindow::testArchive);
  fileMenu->addSeparator();
  connect(fileMenu->addAction(QStringLiteral("退出")), &QAction::triggered, this, &QWidget::close);

  auto *editMenu = menuBar()->addMenu(QStringLiteral("编辑"));
  connect(editMenu->addAction(QStringLiteral("全选")), &QAction::triggered, this, [this] {
    table_->selectAll();
  });
  auto *selectAll = editMenu->actions().last();
  selectAll->setShortcut(QKeySequence::SelectAll);
  auto *viewMenu = menuBar()->addMenu(QStringLiteral("查看"));
  connect(viewMenu->addAction(QStringLiteral("向上")), &QAction::triggered, this, &MainWindow::goUp);
  auto *toolsMenu = menuBar()->addMenu(QStringLiteral("工具"));
  connect(toolsMenu->addAction(QStringLiteral("密码本…")), &QAction::triggered, this,
          &MainWindow::showPasswordBook);
  reportAction_ = toolsMenu->addAction(QStringLiteral("上次解压结果…"));
  reportAction_->setObjectName(QStringLiteral("extractionReportAction"));
  reportAction_->setEnabled(false);
  connect(reportAction_, &QAction::triggered, this, [this] {
    QMessageBox dialog(QMessageBox::Information, QStringLiteral("上次解压结果"),
        QStringLiteral("点击“显示详情”查看已解开的包和未完成分支。"), QMessageBox::Ok, this);
    dialog.setDetailedText(lastExtractReport_);
    dialog.exec();
  });
  auto *helpMenu = menuBar()->addMenu(QStringLiteral("帮助"));
  connect(helpMenu->addAction(QStringLiteral("关于")), &QAction::triggered, this, [this] {
    QMessageBox::about(
        this, QStringLiteral("关于 MilkZip"),
        QStringLiteral("MilkZip %1\n\n查看和解压本机压缩包。密码本只写在 Windows 凭据管理器里。\n"
                       "不会创建 RAR，也不会运行解压出来的程序。")
            .arg(QLatin1String(ARCHIVER_VERSION)));
  });

  auto *toolbar = addToolBar(QStringLiteral("标准"));
  toolbar->setMovable(false);
  toolbar->setFloatable(false);
  auto addFlat = [&](const QString &text, const char *name) {
    auto *button = new QPushButton(text, toolbar);
    button->setIconSize(QSize(22,22));
    button->setIcon(commandIcon(QLatin1String(name)));
    button->setToolTip(text);
    button->setObjectName(name);
    button->setFlat(true);
    toolbar->addWidget(button);
    return button;
  };
  addButton_ = addFlat(QStringLiteral("添加"), "addButton");
  extractButton_ = addFlat(QStringLiteral("解压"), "extractButton");
  quick_ = addFlat("一键解压", "quickExtractButton");
  testButton_ = addFlat(QStringLiteral("测试"), "testButton");
  toolbar->addSeparator();
  openButton_ = addFlat(QStringLiteral("打开"), "openButton");
  infoButton_ = addFlat(QStringLiteral("信息"), "infoButton");
  auto *passwordButton = addFlat(QStringLiteral("密码本"), "passwordButton");
  connect(passwordButton, &QPushButton::clicked, this, &MainWindow::showPasswordBook);

  auto *central = new QWidget(this);
  auto *body = new QHBoxLayout(central);
  body->setContentsMargins(0,0,0,0);
  auto *side = new QWidget(central);
  setupSidebar(side);
  body->addWidget(side);
  auto *toggle = viewMenu->addAction("侧边栏");
  toggle->setCheckable(true);
  toggle->setChecked(true);
  connect(toggle, &QAction::toggled, side, &QWidget::setVisible);
  auto *layout = new QVBoxLayout();
  body->addLayout(layout,1);
  layout->setContentsMargins(4, 10, 12, 8);
  layout->setSpacing(9);
  pathBar_ = new QLineEdit(central);
  pathBar_->setObjectName(QStringLiteral("pathBar"));
  pathBar_->setClearButtonEnabled(false);
  auto *navigation = new QHBoxLayout();
  navigation->setContentsMargins(0, 0, 0, 0);
  navigation->setSpacing(7);
  upButton_ = new QPushButton(central);
  upButton_->setText("↑ 上级");
  upButton_->setObjectName(QStringLiteral("upButton"));
  upButton_->setToolTip(QStringLiteral("上一级（Alt+↑）"));

  navigation->addWidget(upButton_);
  auto *refresh = new QPushButton("⟳ 刷新");
  refresh->setObjectName("refreshButton");
  refresh->setShortcut(Qt::Key_F5);
  connect(refresh, &QPushButton::clicked, this, [this] {
    if (busy_) return;
    if (insideArchive_) openPath(archivePath_);
    else browseDirectory(directory_);
  });
  navigation->addWidget(refresh);
  navigation->addWidget(pathBar_, 3);
  filter_ = new QLineEdit;
  filter_->setObjectName("filterEdit");
  filter_->setPlaceholderText("搜索文件名…");
  filter_->setClearButtonEnabled(true);
  navigation->addWidget(filter_,1);
  layout->addLayout(navigation);
  banner_ = new QWidget;
  banner_->setObjectName("banner");
  auto *context = new QHBoxLayout(banner_);
  context->setContentsMargins(10,5,6,5);
  auto *badge = new QLabel;
  badge->setPixmap(commandIcon("package").pixmap(20,20));
  context->addWidget(badge);
  summary_ = new QLabel;
  summary_->setTextFormat(Qt::PlainText);
  summary_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  context->addWidget(summary_,1);
  auto *unpack = new QPushButton("一键解压到同名文件夹");
  auto *back = new QPushButton("返回所在目录");
  context->addWidget(unpack);
  context->addWidget(back);
  connect(unpack,&QPushButton::clicked,quick_,&QPushButton::click);
  connect(back,&QPushButton::clicked,this,[this]{ browseDirectory(directory_); });
  layout->addWidget(banner_);
  model_ = new ArchiveModel(this);
  connect(filter_,&QLineEdit::textChanged,model_,&ArchiveModel::filter);
  table_ = new QTableView(central);
  table_->setObjectName(QStringLiteral("archiveTable"));
  table_->setModel(model_);
  table_->setMouseTracking(true);
  table_->horizontalHeader()->setMinimumSectionSize(105);
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
  table_->setShowGrid(false);
  table_->setWordWrap(false);
  table_->setTextElideMode(Qt::ElideRight);
  table_->setAlternatingRowColors(true);
  table_->setSortingEnabled(true);
  table_->sortByColumn(0, Qt::AscendingOrder);
  table_->verticalHeader()->setDefaultSectionSize(34);
  table_->setIconSize(QSize(18, 18));
  table_->verticalHeader()->hide();
  table_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  table_->horizontalHeader()->setStretchLastSection(true);
  table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  table_->setColumnWidth(1, 120);
  table_->setColumnWidth(2, 110);
  table_->setColumnWidth(3, 160);
  layout->addWidget(table_, 1);
  setCentralWidget(central);

  progress_ = new QProgressBar(this);
  progress_->setObjectName(QStringLiteral("progressBar"));
  progress_->setVisible(false);
  cancelButton_ = new QPushButton(QStringLiteral("取消解压"), this);
  cancelButton_->setObjectName(QStringLiteral("cancelButton"));
  cancelButton_->setVisible(false);
  status_ = new QLabel(this);
  status_->setObjectName(QStringLiteral("statusLabel"));
  status_->setTextFormat(Qt::PlainText);
  status_->setMargin(6);
  status_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
  statusBar()->addWidget(status_, 1);
  completion_ = new QWidget;
  auto *actions = new QHBoxLayout(completion_);
  actions->setContentsMargins(0,0,0,0);
  auto *browseOutput = new QPushButton("打开输出目录");
  auto *reveal = new QPushButton("在系统管理器中显示");
  actions->addWidget(browseOutput);
  actions->addWidget(reveal);
  connect(browseOutput,&QPushButton::clicked,this,[this]{ browseDirectory(output_); });
  connect(reveal,&QPushButton::clicked,this,[this]{ QDesktopServices::openUrl(QUrl::fromLocalFile(output_)); });
  statusBar()->addPermanentWidget(completion_);
  completion_->hide();
  setupActions();
  auto *offline = new QLabel(QStringLiteral("● 本地处理 · 无需联网"), this);
  offline->setStyleSheet(QStringLiteral("color: #15803D; padding: 4px 10px;"));
  statusBar()->addPermanentWidget(offline);
  statusBar()->addPermanentWidget(progress_);
  statusBar()->addPermanentWidget(cancelButton_);

  connect(openButton_, &QPushButton::clicked, this, &MainWindow::chooseArchive);
  connect(addButton_, &QPushButton::clicked, this, &MainWindow::addFiles);
  connect(extractButton_, &QPushButton::clicked, this, [this] {
    const QString source = selectedSource();
    if (busy_ || source.isEmpty()) return;
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("解压"));
    auto *box = new QVBoxLayout(&dialog);
    auto *edit = new QLineEdit(QDir::toNativeSeparators(suggestedExtractDirectory(source)), &dialog);
    edit->setObjectName(QStringLiteral("destinationEdit"));
    auto *browse = new QPushButton(QStringLiteral("浏览…"), &dialog);
    auto *row = new QHBoxLayout();
    row->addWidget(edit, 1);
    row->addWidget(browse);
    box->addWidget(new QLabel(QStringLiteral("解压到"), &dialog));
    box->addLayout(row);
    dialog.resize(600, 420);
    edit->setCursorPosition(static_cast<int>(edit->text().size()));
    box->setContentsMargins(22,20,22,20);
    box->setSpacing(13);
    auto *nested = new QCheckBox(QStringLiteral("自动解开内层压缩包，直到没有压缩包"), &dialog);
    nested->setChecked(true);
    nested->setObjectName(QStringLiteral("nestedCheck"));
    box->addWidget(nested);
    auto *form = new QFormLayout();
    auto *depth = new QSpinBox(&dialog);
    depth->setObjectName(QStringLiteral("maxDepthSpin"));
    depth->setRange(1, 32);
    depth->setValue(nestedDepth_);
    depth->setSuffix(QStringLiteral(" 层"));
    form->addRow(QStringLiteral("最多解开"), depth);
    auto *mode = new QComboBox(&dialog);
    mode->setObjectName(QStringLiteral("nestedModeCombo"));
    mode->addItems({QStringLiteral("全部自动解开（多个包分别存放）"), QStringLiteral("每层让我选择继续或停止")});
    mode->setCurrentIndex(askLayers_ ? 1 : 0);
    form->addRow(QStringLiteral("内层处理"), mode);
    auto *limit = new QComboBox(&dialog);
    limit->addItems({QStringLiteral("64 GiB"), QStringLiteral("4 GiB"), QStringLiteral("16 GiB")});
    limit->setCurrentIndex(nestedByteLimitGiB_ == 4 ? 1 : nestedByteLimitGiB_ == 16 ? 2 : 0);
    form->addRow(QStringLiteral("累计解压上限"), limit);
    box->addLayout(form);
    auto *keep = new QCheckBox(QStringLiteral("保留解出的中间压缩包"), &dialog);
    keep->setChecked(keepIntermediate_);
    box->addWidget(keep);
    auto *deletion = new QHBoxLayout;
    auto *check = new QCheckBox(remove_->text());
    check->setObjectName("dialogDeleteSourceCheck");
    check->setChecked(remove_->isChecked());
    auto *choice = new QComboBox;
    choice->setObjectName("dialogDeleteSourceModeCombo");
    choice->addItems({removeMode_->itemText(0),removeMode_->itemText(1)});
    choice->setCurrentIndex(removeMode_->currentIndex());
    choice->setEnabled(check->isChecked());
    connect(check,&QCheckBox::toggled,choice,&QWidget::setEnabled);
    connect(check,&QCheckBox::toggled,remove_,&QCheckBox::setChecked);
    connect(remove_,&QCheckBox::toggled,check,&QCheckBox::setChecked);
    connect(choice,&QComboBox::currentIndexChanged,removeMode_,&QComboBox::setCurrentIndex);
    connect(removeMode_,&QComboBox::currentIndexChanged,choice,&QComboBox::setCurrentIndex);
    deletion->addWidget(check);
    deletion->addWidget(choice);
    box->addLayout(deletion);
    auto *note = new QLabel("仅在全部成功后删除原包及分卷。彻底删除无法撤销，设置会自动保存。", &dialog);
    note->setStyleSheet("color:#475569");
    note->setWordWrap(true);
    box->addWidget(note);
    connect(nested, &QCheckBox::toggled, &dialog, [=](bool enabled) {
      depth->setEnabled(enabled); mode->setEnabled(enabled); keep->setEnabled(enabled);
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    chineseButtons(buttons);
    auto *ok = buttons->button(QDialogButtonBox::Ok);
    ok->setObjectName(QStringLiteral("extractOk"));
    ok->setText(QStringLiteral("确定"));
    ok->setStyleSheet("QPushButton { background:#2563EB; color:white; padding:6px 18px }"
                      "QPushButton:hover { background:#1D4ED8 }");
    box->addWidget(buttons);
    connect(browse, &QPushButton::clicked, &dialog, [this, edit] {
      const QString start = existingDirectoryForDialog(edit->text());
      const QString path =
          QFileDialog::getExistingDirectory(this, QStringLiteral("选择输出文件夹"), start);
      if (!path.isEmpty()) edit->setText(QDir::toNativeSeparators(path));
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    nestedDepth_ = depth->value();
    askLayers_ = mode->currentIndex() == 1;
    keepIntermediate_ = keep->isChecked();
    nestedByteLimitGiB_ = limit->currentIndex() == 1 ? 4 : limit->currentIndex() == 2 ? 16 : 64;
    startExtract(source, normalizeExtractDirectory(edit->text(), source), nested->isChecked());
  });
  connect(testButton_, &QPushButton::clicked, this, &MainWindow::testArchive);
  connect(infoButton_, &QPushButton::clicked, this, &MainWindow::showInfo);
  connect(upButton_, &QPushButton::clicked, this, &MainWindow::goUp);
  connect(cancelButton_, &QPushButton::clicked, this, &MainWindow::cancelExtraction);
  connect(pathBar_, &QLineEdit::returnPressed, this, [this] {
    const QString path = QDir::fromNativeSeparators(pathBar_->text().trimmed());
    QFileInfo info(path);
    if (info.isDir()) browseDirectory(info.absoluteFilePath());
    else if (info.isFile()) openPath(info.absoluteFilePath());
  });
  connect(table_, &QTableView::doubleClicked, this, &MainWindow::activateRow);
  auto *enter = new QAction(this);
  enter->setShortcut(QKeySequence(Qt::Key_Return));
  enter->setShortcutContext(Qt::WidgetShortcut);
  table_->addAction(enter);
  connect(enter, &QAction::triggered, this, [this] { activateRow(table_->currentIndex()); });
  timer_ = new QTimer(this);
  timer_->setInterval(100);
  connect(timer_, &QTimer::timeout, this, &MainWindow::refreshProgress);
  setBusy(false);
  browseDirectory(QDir::homePath());
}

MainWindow::~MainWindow() = default;

void MainWindow::setBusy(bool busy, bool extracting) {
  busy_ = busy;
  extracting_ = extracting;
  openButton_->setEnabled(!busy);
  addButton_->setEnabled(!busy && !insideArchive_);
  updateCommands();
  banner_->setVisible(insideArchive_);
  banner_->setEnabled(!busy);
  remove_->setEnabled(!busy);
  removeMode_->setEnabled(!busy && remove_->isChecked());
  filter_->setEnabled(!busy);
  if (busy) {
    completion_->hide();
    status_->setToolTip({});
  }
  testButton_->setEnabled(!busy && archive_ != nullptr);
  infoButton_->setEnabled(!busy);
  upButton_->setEnabled(!busy);
  pathBar_->setEnabled(!busy);
  cancelButton_->setVisible(busy && extracting);
  cancelButton_->setEnabled(busy && extracting);
  progress_->setVisible(busy);
  if (busy) {
    progress_->setRange(0, 0);
    timer_->start();
  } else {
    timer_->stop();
  }
}

void MainWindow::browseDirectory(const QString &path) {
  QFileInfo info(path);
  if (!info.isDir()) return;
  filter_->clear();
  insideArchive_ = false;
  archive_.reset();
  archiveRows_.clear();
  archivePrefix_.clear();
  directory_ = info.absoluteFilePath();
  pathBar_->setText(QDir::toNativeSeparators(directory_));
  setWindowTitle(QStringLiteral("MilkZip"));
  QVector<ArchiveRow> rows;
  if (!info.isRoot()) {
    ArchiveRow parent;
    parent.name = QStringLiteral("..");
    parent.path = info.dir().absolutePath();
    parent.directory = true;
    parent.parent = true;
    rows.push_back(parent);
  }
  const auto entries = QDir(directory_).entryInfoList(
      QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDir::DirsFirst | QDir::Name);
  for (const QFileInfo &entry : entries) {
    ArchiveRow row;
    row.name = entry.fileName();
    row.path = entry.absoluteFilePath();
    row.size = entry.isDir() ? 0 : static_cast<uint64_t>(entry.size());
    row.modified = entry.lastModified().toSecsSinceEpoch();
    row.directory = entry.isDir();
    row.symlink = entry.isSymLink();
    row.archive = !entry.isDir() && hasArchiveIconSuffix(entry.fileName());
    rows.push_back(row);
  }
  model_->setRows(rows);
  status_->setText(QStringLiteral("%1 个对象").arg(entries.size()));
  setBusy(false);
}

void MainWindow::fillArchiveRows(const QVector<ArchiveRow> &rows) {
  QVector<ArchiveRow> view;
  if (!archivePrefix_.isEmpty()) {
    ArchiveRow parent;
    parent.name = QStringLiteral("..");
    parent.parent = true;
    parent.directory = true;
    view.push_back(parent);
  }
  // A ZIP may list a directory explicitly and also list files below it.
  // Both paths must produce exactly one row for that directory.
  QSet<QString> folders;
  for (const ArchiveRow &row : rows) {
    if (!row.path.startsWith(archivePrefix_)) continue;
    const QString rest = row.path.mid(archivePrefix_.size());
    if (rest.isEmpty()) continue;
    const int slash = rest.indexOf(QLatin1Char('/'));
    if (slash >= 0) {
      const QString folder = rest.left(slash);
      if (folders.contains(folder)) continue;
      folders.insert(folder);
      ArchiveRow dir;
      dir.name = folder;
      dir.path = archivePrefix_ + folder + QLatin1Char('/');
      dir.directory = true;
      view.push_back(dir);
    } else if (row.directory) {
      if (folders.contains(rest)) continue;
      folders.insert(rest);
      ArchiveRow dir = row;
      dir.name = rest;
      view.push_back(dir);
    } else {
      ArchiveRow file = row;
      file.name = rest;
      view.push_back(file);
    }
  }
  model_->setRows(view);
}

void MainWindow::enterArchiveFolder(const QString &prefix) {
  filter_->clear();
  archivePrefix_ = prefix;
  pathBar_->setText(QDir::toNativeSeparators(archivePath_) + QLatin1Char('/') +
                    archivePrefix_.left(archivePrefix_.size() - (archivePrefix_.endsWith(QLatin1Char('/')) ? 1 : 0)));
  fillArchiveRows(archiveRows_);
}

void MainWindow::goUp() {
  if (busy_) return;
  if (insideArchive_) {
    if (!archivePrefix_.isEmpty()) {
      QString prefix = archivePrefix_;
      if (prefix.endsWith(QLatin1Char('/'))) prefix.chop(1);
      const int slash = prefix.lastIndexOf(QLatin1Char('/'));
      enterArchiveFolder(slash < 0 ? QString() : prefix.left(slash + 1));
      return;
    }
    const QString back = QFileInfo(archivePath_).absolutePath();
    browseDirectory(back);
    return;
  }
  QDir dir(directory_);
  if (dir.cdUp()) browseDirectory(dir.absolutePath());
}

void MainWindow::activateRow(const QModelIndex &index) {
  if (busy_) return;
  const ArchiveRow *row = model_->rowAt(index.row());
  if (!row) return;
  if (row->parent) {
    goUp();
    return;
  }
  if (insideArchive_) {
    if (row->directory) {
      const QString path = row->path;
      enterArchiveFolder(path.endsWith(QLatin1Char('/')) ? path : path + QLatin1Char('/'));
    } else {
      // The inner entry cannot be opened directly; run the same default
      // nested extraction as the toolbar button on the containing archive.
      const QString path = archivePath_;
      quickExtract(path);
    }
    return;
  }
  if (row->directory) {
    const QString path = row->path;
    browseDirectory(path);
  } else {
    // Copy before any model reset; rows_ owns the original string.
    const QString path = row->path;
    quickExtract(path);
  }
}

void MainWindow::chooseArchive() {
  if (busy_) return;
#ifdef Q_OS_WIN
  const QString allFiles = QStringLiteral("所有文件 (*.*)");
#else
  const QString allFiles = QStringLiteral("所有文件 (*)");
#endif
  const QString path = QFileDialog::getOpenFileName(
      this, QStringLiteral("打开压缩包（按文件内容识别）"), directory_, allFiles +
      QStringLiteral(";;常见压缩包 (*.zip *.7z *.tar *.tgz *.tar.gz *.tbz *.tbz2 *.tar.bz2 "
                     "*.txz *.tar.xz *.tzst *.tar.zst *.rar *.001 *.gz *.bz2 *.xz *.zst *.lz4 *.lzma *.Z "
                     "*.cab *.iso *.udf *.wim *.swm *.arj *.lzh *.lha *.cpio *.ar *.deb *.rpm *.dmg *.xar "
                     "*.mp4 *.mkv *.avi *.mov *.m4v *.webm *.jpg *.jpeg *.png *.gif *.bmp *.webp *.exe *.sfx *.zipsc *.pdf)"));
  if (!path.isEmpty()) openPath(path);
}

void MainWindow::addFiles() {
  if (busy_ || insideArchive_) return;
  const QStringList files = QFileDialog::getOpenFileNames(this, QStringLiteral("添加到压缩包"), directory_);
  createZip(files);
}

void MainWindow::createZip(const QStringList &files) {
  if (files.isEmpty()) return;
  const QString zip = QFileDialog::getSaveFileName(this, QStringLiteral("保存 ZIP"), directory_,
                                                   QStringLiteral("ZIP (*.zip)"));
  if (zip.isEmpty()) return;
  QByteArray zipBytes = zip.toUtf8();
  QVector<QByteArray> stored;
  QVector<const char *> views;
  for (const QString &file : files) {
    stored.append(file.toUtf8());
    views.append(stored.back().constData());
  }
  const int code = archiver_create_zip(zipBytes.constData(), views.data(), static_cast<uint32_t>(views.size()));
  if (code != ARCHIVER_OK) showError(code, {});
  else {
    status_->setText(QStringLiteral("已创建 %1").arg(QDir::toNativeSeparators(zip)));
    browseDirectory(QFileInfo(zip).absolutePath());
  }
}

void MainWindow::testArchive() {
  if (busy_ || !archive_) return;
  auto session = archive_;
  setBusy(true);
  status_->setText(QStringLiteral("正在测试压缩包…"));
  auto *watcher = new QFutureWatcher<ExtractResult>(this);
  connect(watcher, &QFutureWatcher<ExtractResult>::finished, this, [this, watcher] {
    const auto result = watcher->result();
    watcher->deleteLater();
    setBusy(false);
    if (closeAfterFinish_) { close(); return; }
    if (result.code == ARCHIVER_OK) status_->setText(QStringLiteral("测试通过。"));
    else showError(result.code, result.detail);
  });
  watcher->setFuture(QtConcurrent::run([session] {
    ExtractResult result;
    result.code = archiver_test(session->handle, session->secret ? session->secret->bytes.constData() : nullptr);
    result.detail = QString::fromUtf8(archiver_message(session->handle));
    return result;
  }));
}

void MainWindow::showInfo() {
  if (insideArchive_) {
    uint32_t count = 0;
    archiver_entry_count(archive_->handle, &count);
    uint64_t bytes = 0;
    uint64_t packed = 0;
    for (const ArchiveRow &row : archiveRows_) {
      if (!row.directory) {
        bytes += row.size;
        packed += row.packed;
      }
    }
    QMessageBox::information(
        this, QStringLiteral("信息"),
        QStringLiteral("文件：%1\n大小：%2\n压缩后大小：%3\n%4")
            .arg(count)
            .arg(QLocale().formattedDataSize(bytes))
            .arg(QLocale().formattedDataSize(packed))
            .arg(QDir::toNativeSeparators(archivePath_)));
    return;
  }
  status_->setText(QStringLiteral("%1").arg(QDir::toNativeSeparators(directory_)));
}

void MainWindow::showPasswordBook() {
  if (busy_) return;
  if (!PasswordBook::available()) {
    QMessageBox::information(this, QStringLiteral("密码本"),
                             QStringLiteral("当前发布版使用 Windows 凭据管理器保存密码。其他系统暂不提供持久密码本。"));
    return;
  }
  QVector<QByteArray> items = PasswordBook::load();
  QDialog dialog(this);
  dialog.setWindowTitle(QStringLiteral("本地密码本"));
  dialog.resize(480, 400);
  auto *layout = new QVBoxLayout(&dialog);
  layout->setContentsMargins(20,20,20,20);
  layout->setSpacing(12);
  auto *hint = new QLabel(QStringLiteral("按列表顺序尝试，全部失败后再询问。最多 64 条，每条不超过 1024 UTF-8 字节。"), &dialog);
  hint->setWordWrap(true);
  layout->addWidget(hint);
  auto *list = new QListWidget(&dialog);
  list->setObjectName(QStringLiteral("passwordList"));
  auto refill = [&] {
    list->clear();
    for (int i = 0; i < items.size(); ++i)
      list->addItem(QStringLiteral("密码 %1    ••••••••").arg(i + 1));
  };
  auto add = [&](const QByteArray &value) {
    if (value.isEmpty() || value.size() > PasswordBook::maxPasswordBytes || value.contains('\0') ||
        items.contains(value) || items.size() >= PasswordBook::maxPasswords) return false;
    items.append(value);
    return true;
  };
  refill();
  layout->addWidget(list);
  auto *row = new QHBoxLayout();
  auto *create = new QPushButton(QStringLiteral("添加…"), &dialog);
  create->setObjectName(QStringLiteral("addPasswordButton"));
  auto *edit = new QPushButton(QStringLiteral("修改…"), &dialog);
  auto *import = new QPushButton(QStringLiteral("导入文本…"), &dialog);
  auto *remove = new QPushButton(QStringLiteral("删除"), &dialog);
  auto *up = new QPushButton(QStringLiteral("上移"), &dialog);
  auto *down = new QPushButton(QStringLiteral("下移"), &dialog);
  for (auto *button : {create, edit, import, remove, up, down}) row->addWidget(button);
  layout->addLayout(row);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    chineseButtons(buttons);
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
    if (PasswordBook::store(items)) dialog.accept();
    else QMessageBox::warning(&dialog, QStringLiteral("保存失败"), QStringLiteral("无法写入 Windows 凭据管理器。原密码本已保留。"));
  });
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  auto input = [&](bool editing) {
    const int selected = list->currentRow();
    if (editing && selected < 0) return;
    bool accepted = false;
    QString value = QInputDialog::getText(&dialog, editing ? QStringLiteral("修改密码") : QStringLiteral("添加密码"),
        QStringLiteral("密码（保留前后空格）"), QLineEdit::Password, {}, &accepted);
    if (accepted) {
      QByteArray bytes = value.toUtf8();
      if (editing && !bytes.isEmpty() && bytes.size() <= PasswordBook::maxPasswordBytes && !bytes.contains('\0')) {
        volatile char *data = items[selected].data();
        for (qsizetype i = 0; i < items[selected].size(); ++i) data[i] = 0;
        items[selected] = bytes;
      } else if (!editing && add(bytes)) {
        // Added above.
      } else QMessageBox::information(&dialog, QStringLiteral("未添加"), QStringLiteral("密码为空、重复、过长或列表已满。"));
      volatile char *data = bytes.data();
      for (qsizetype i = 0; i < bytes.size(); ++i) data[i] = 0;
      refill();
    }
    value.fill(QChar(0));
  };
  connect(create, &QPushButton::clicked, &dialog, [&] { input(false); });
  connect(edit, &QPushButton::clicked, &dialog, [&] { input(true); });
  connect(import, &QPushButton::clicked, &dialog, [&] {
    const QString path = QFileDialog::getOpenFileName(&dialog, QStringLiteral("导入 UTF-8 密码文本（每行一个）"), {}, QStringLiteral("文本 (*.txt);;所有文件 (*)"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024) {
      QMessageBox::warning(&dialog, QStringLiteral("无法导入"), QStringLiteral("请选择可读且不超过 1 MiB 的 UTF-8 文本。"));
      return;
    }
    QByteArray content = file.readAll();
    if (content.startsWith("\xef\xbb\xbf")) content.remove(0, 3);
    auto lines = content.split('\n');
    int added = 0;
    for (auto &line : lines) {
      if (line.endsWith('\r')) line.chop(1);
      // Reject invalid UTF-8 instead of silently changing a password.
      if (QString::fromUtf8(line).toUtf8() == line && add(line)) ++added;
      volatile char *data = line.data();
      for (qsizetype i = 0; i < line.size(); ++i) data[i] = 0;
    }
    volatile char *data = content.data();
    for (qsizetype i = 0; i < content.size(); ++i) data[i] = 0;
    refill();
    QMessageBox::information(&dialog, QStringLiteral("导入完成"), QStringLiteral("已添加 %1 条。空行、重复项、过长项及超出容量的行已跳过。点击保存后生效。").arg(added));
  });
  connect(up, &QPushButton::clicked, &dialog, [&] {
    const int index = list->currentRow();
    if (index <= 0) return;
    std::swap(items[index], items[index - 1]); refill(); list->setCurrentRow(index - 1);
  });
  connect(down, &QPushButton::clicked, &dialog, [&] {
    const int index = list->currentRow();
    if (index < 0 || index + 1 >= items.size()) return;
    std::swap(items[index], items[index + 1]); refill(); list->setCurrentRow(index + 1);
  });
  connect(remove, &QPushButton::clicked, &dialog, [&] {
    const int index = list->currentRow();
    if (index < 0) return;
    volatile char *data = items[index].data();
    for (qsizetype i = 0; i < items[index].size(); ++i) data[i] = 0;
    items.removeAt(index); refill();
  });
  dialog.exec();
  wipeList(items);
}

void MainWindow::openPath(QString path) {
  if (busy_) return;
  if (QFileInfo(path).isDir()) { browseDirectory(path); return; }
  filter_->clear();
  if (!QFileInfo(path).isFile()) {
    showError(ARCHIVER_ERR_IO, {});
    return;
  }
  // path is a copy: clearing the model below must not invalidate it.
  archive_.reset();
  model_->setRows({});
  archiveRows_.clear();
  archivePrefix_.clear();
  insideArchive_ = false;
  archivePath_ = QFileInfo(path).absoluteFilePath();
  directory_ = QFileInfo(path).absolutePath();
  pathBar_->setText(QDir::toNativeSeparators(archivePath_));
  setWindowTitle(QFileInfo(path).fileName() + QStringLiteral(" — MilkZip"));
  startOpen(archivePath_);
}

void MainWindow::quickExtract(const QString &source) {
  if (busy_) return;
  const QString path = source;
  if (!QFileInfo(path).isFile()) {
    showError(ARCHIVER_ERR_IO, {});
    return;
  }
  QString dest = suggestedExtractDirectory(path);
  if (QFileInfo::exists(dest)) {
    const QFileInfo base(dest);
    const QString parent = base.absolutePath();
    const QString name = base.fileName();
    int suffix = 2;
    do {
      dest = QDir(parent).filePath(QStringLiteral("%1 (%2)").arg(name).arg(suffix));
      ++suffix;
    } while (QFileInfo::exists(dest) && suffix < 1000);
  }
  // Defaults: nested to the depth limit, no layer prompts, no intermediate
  // archives. The only dialog this can open is the password prompt.
  startExtract(path, dest, true, {}, true);
}

std::shared_ptr<DesktopSecret> MainWindow::askPassword(bool rejected, bool *save, const QString &filename) {
  if (save) *save = false;
  QDialog dialog(this);
  dialog.setObjectName(QStringLiteral("archivePasswordDialog"));
  dialog.setWindowTitle(QStringLiteral("压缩包密码"));
  dialog.resize(400, 180);
  auto *layout = new QVBoxLayout(&dialog);
  layout->setContentsMargins(20,20,20,20);
  layout->setSpacing(12);
  auto *title = new QLabel(filename);
  title->setTextFormat(Qt::PlainText);
  title->setWordWrap(true);
  title->setProperty("heading",true);
  layout->addWidget(title);
  layout->addWidget(new QLabel(rejected ? QStringLiteral("密码不正确，请重试。")
      : QStringLiteral("已尝试本次密码和本地密码本，请输入其他密码。"), &dialog));
  auto *edit = new QLineEdit(&dialog);
  edit->setObjectName(QStringLiteral("passwordEdit"));
  edit->setEchoMode(QLineEdit::Normal);
  auto *field = new QHBoxLayout;
  auto *toggle = new QPushButton("隐藏");
  toggle->setAutoDefault(false);
  connect(toggle,&QPushButton::clicked,edit,[edit,toggle]{
    bool hide = edit->echoMode() == QLineEdit::Normal;
    edit->setEchoMode(hide ? QLineEdit::Password : QLineEdit::Normal);
    toggle->setText(hide ? "显示" : "隐藏");
  });
  field->addWidget(edit,1);
  field->addWidget(toggle);
  layout->addLayout(field);
  auto *keep = new QCheckBox(QStringLiteral("验证成功后保存到本地密码本"), &dialog);
  keep->setVisible(PasswordBook::available());
  layout->addWidget(keep);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    chineseButtons(buttons);
  buttons->button(QDialogButtonBox::Ok)->setObjectName(QStringLiteral("passwordOk"));
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  edit->setFocus();
  if (dialog.exec() != QDialog::Accepted) { edit->clear(); return {}; }
  if (save) *save = keep->isChecked();
  auto secret = std::make_shared<DesktopSecret>();
  secret->bytes = edit->text().toUtf8();
  edit->clear();
  return secret;
}

void MainWindow::startOpen(const QString &path, std::shared_ptr<DesktopSecret> secret, bool save) {
  work_ = std::make_shared<DesktopWorkState>();
  auto state = work_;
  setBusy(true);
  status_->setText(QStringLiteral("正在打开…"));
  auto *watcher = new QFutureWatcher<OpenResult>(this);
  connect(watcher, &QFutureWatcher<OpenResult>::finished, this, [this, watcher, path, secret, save] {
    OpenResult result = watcher->result();
    watcher->deleteLater();
    if (result.code == ARCHIVER_OK) {
      archive_ = result.session;
      insideArchive_ = true;
      archiveRows_ = result.rows;
      recent_.prepend(path);
      updateRecent();
      summary_->setText(QString("%1   ·   %2 项   ·   %3").arg(QFileInfo(path).fileName())
                        .arg(result.rows.size()).arg(QLocale().formattedDataSize(result.total)));
      summary_->setToolTip(summary_->text());
      if (save && secret && result.session->secret && result.session->secret->bytes == secret->bytes && !savePassword(secret->bytes))
        QMessageBox::warning(this, QStringLiteral("密码未保存"), QStringLiteral("密码已验证，但密码本已满或无法写入。"));
    }
    setBusy(false);
    if (closeAfterFinish_) {
      close();
      return;
    }
    if (result.code == ARCHIVER_ERR_PASSWORD_REQUIRED || result.code == ARCHIVER_ERR_PASSWORD) {
      bool save = false;
      auto nextSecret = askPassword(secret != nullptr || result.code == ARCHIVER_ERR_PASSWORD, &save, QFileInfo(path).fileName());
      if (nextSecret) {
        startOpen(path, std::move(nextSecret), save);
      } else {
        insideArchive_ = false;
        model_->setRows({});
        status_->setText(QStringLiteral("已取消密码输入。"));
      }
      return;
    }
    if (result.code != ARCHIVER_OK) {
      insideArchive_ = false;
      showError(result.code, result.detail);
      browseDirectory(QFileInfo(path).absolutePath());
      return;
    }
    archivePrefix_.clear();
    fillArchiveRows(archiveRows_);
    status_->setText(QStringLiteral("共 %1 项 · %2")
                         .arg(QLocale().toString(static_cast<qlonglong>(result.rows.size())))
                         .arg(QLocale().formattedDataSize(result.total)));
  });
  watcher->setFuture(QtConcurrent::run([path, secret, state] {
    OpenResult result;
    result.session = std::make_shared<ArchiveSession>();
    QVector<QByteArray> book = PasswordBook::load();
    if (secret && !secret->bytes.isEmpty()) book.prepend(secret->bytes);
    QVector<const char *> views;
    for (const QByteArray &item : book) views.append(item.constData());
    try {
      const QByteArray pathBytes = path.toUtf8();
      int32_t matched = -1;
      result.code = archiver_open_with_passwords(
          pathBytes.constData(), nullptr, views.isEmpty() ? nullptr : views.data(),
          static_cast<uint32_t>(views.size()), &matched, &result.session->handle);
      result.detail = QString::fromUtf8(archiver_message(result.session->handle));
      result.matched = matched;
      if (result.code == ARCHIVER_OK && matched >= 0 && matched < book.size()) {
        result.session->secret = std::make_shared<DesktopSecret>();
        result.session->secret->bytes = book.at(matched);
      }
      if (result.code == ARCHIVER_OK) {
        uint32_t count = 0;
        result.code = archiver_entry_count(result.session->handle, &count);
        result.rows.reserve(static_cast<int>(count));
        for (uint32_t i = 0; result.code == ARCHIVER_OK && i < count; ++i) {
          if (state->cancel.load()) {
            result.code = ARCHIVER_ERR_CANCELLED;
            break;
          }
          ArchiverEntry entry = {};
          result.code = archiver_entry_at(result.session->handle, i, &entry);
          if (result.code != ARCHIVER_OK) break;
          ArchiveRow row;
          row.path = QString::fromUtf8(entry.path);
          row.name = row.path;
          row.archive = hasArchiveIconSuffix(row.name);
          row.size = entry.size;
          row.packed = entry.packed_size;
          row.hasPacked = true;
          row.modified = entry.modified_unix;
          row.directory = entry.is_directory != 0;
          row.symlink = entry.is_symlink != 0;
          archiver_entry_free(&entry);
          if (!row.directory) result.total += row.size;
          result.rows.push_back(std::move(row));
        }
      }
    } catch (const std::exception &) {
      result.code = ARCHIVER_ERR_IO;
    } catch (...) {
      result.code = ARCHIVER_ERR_FORMAT;
    }
    wipeList(book);
    return result;
  }));
}

void MainWindow::startExtract(const QString &sourcePath, const QString &dest, bool nested,
                              std::shared_ptr<DesktopSecret> secret, bool quick) {
  if (busy_ || sourcePath.isEmpty()) return;
  if (dest.isEmpty() || !QDir::isAbsolutePath(dest)) {
    status_->setText(QStringLiteral("请选择一个完整的输出文件夹路径。"));
    return;
  }
  if (!secret && archive_ && sourcePath == archivePath_) secret = archive_->secret;
  work_ = std::make_shared<DesktopWorkState>();
  auto state = work_;
  const QString path = QFileInfo(sourcePath).absoluteFilePath();
  const bool deleteSource = remove_->isChecked();
  const bool permanent = removeMode_->currentIndex() == 1;
  const int depth = quick ? 32 : (nested ? nestedDepth_ : 1);
  const bool askLayers = !quick && nested && askLayers_;
  const bool keep = quick ? false : keepIntermediate_;
  const uint64_t byteLimit = quick ? (64ull << 30)
                                   : static_cast<uint64_t>(nestedByteLimitGiB_) << 30;
  setBusy(true, true);
  status_->setText(QStringLiteral("正在解压…"));
  auto *watcher = new QFutureWatcher<ExtractResult>(this);
  connect(watcher, &QFutureWatcher<ExtractResult>::finished, this, [this, watcher, dest, path, deleteSource, permanent] {
    const ExtractResult result = watcher->result();
    watcher->deleteLater();
    setBusy(false);
    lastExtractReport_ = QStringLiteral("输出位置：%1\n").arg(QDir::toNativeSeparators(dest)) + result.detail;
    lastExtractReport_.replace(QStringLiteral("archives extracted: "), QStringLiteral("已解开的包数："));
    lastExtractReport_.replace(QStringLiteral("failed branch reports: "), QStringLiteral("未完成分支记录数："));
    lastExtractReport_.replace(QStringLiteral("extracted: "), QStringLiteral("已解开："));
    lastExtractReport_.replace(QStringLiteral("kept container: "), QStringLiteral("保留成品文件："));
    lastExtractReport_.replace(QStringLiteral("failed [format]: "), QStringLiteral("未解开（损坏或不完整）："));
    lastExtractReport_.replace(QStringLiteral("failed [missing-volume]: "), QStringLiteral("未解开（缺少分卷）："));
    lastExtractReport_.replace(QStringLiteral("failed [password-required]: "), QStringLiteral("未解开（需要密码）："));
    lastExtractReport_.replace(QStringLiteral("failed [unsupported]: "), QStringLiteral("未解开（暂不支持）："));
    reportAction_->setEnabled(true);
    if (closeAfterFinish_) { close(); return; }
    if (result.code == ARCHIVER_ERR_CANCELLED || work_->cancel.load())
      status_->setText(QStringLiteral("已取消解压。已完成的文件和文件夹可能保留。"));
    else if (result.code != ARCHIVER_OK) showError(result.code, lastExtractReport_);
    else {
      QString message = "解压完成";
      if (deleteSource) {
        QFileInfoList volumes = result.sources;
        // For native formats, a handler can request arbitrary sibling names.
        // Restrict deletion to the existing explicit volume families.
        if (!result.numeric) {
          const auto family = collectSourceVolumePaths(path);
          volumes.removeIf([&](const QFileInfo &item) { return !family.contains(item.absoluteFilePath()); });
        }
        const bool viewing = archive_ && (archivePath_ == path || volumes.contains(QFileInfo(archivePath_)));
        if (viewing) archive_.reset();
        QStringList failed;
        if (volumes.isEmpty()) failed.append(path);
        for (const auto &before : volumes) {
          const QString file = before.absoluteFilePath();
          const QFileInfo now(file);
          if (!now.isFile() || now.isSymLink() != before.isSymLink() ||
              now.size() != before.size() || now.lastModified() != before.lastModified() ||
              !(permanent ? QFile::remove(file) : QFile::moveToTrash(file))) failed.append(file);
          else recent_.removeAll(file);
        }
        updateRecent();
        if (viewing) browseDirectory(dest);
        else if (!insideArchive_) browseDirectory(directory_);
        if (!failed.isEmpty()) {
          message += " · 原包删除失败 " + QString::number(failed.size()) + " 项（详见解压结果）";
          lastExtractReport_ += "\n未删除文件：\n" + failed.join("\n");
        } else message += permanent ? " · 已彻底删除原包" : " · 已移至回收站";
      }
      status_->setText(message);
      status_->setToolTip(dest);
      output_ = dest;
      completion_->show();
    }
    if (result.passwordSaveFailed)
      QMessageBox::warning(this, QStringLiteral("密码未保存"), QStringLiteral("密码已验证，但密码本已满或无法写入。"));
  });
  watcher->setFuture(QtConcurrent::run([this, secret, state, dest, path, depth, askLayers, keep, byteLimit, deleteSource] {
    ExtractResult result;
    QVector<QByteArray> book = PasswordBook::load();
    if (secret && !book.contains(secret->bytes)) book.prepend(secret->bytes);
    QVector<const char *> views;
    for (const QByteArray &item : book) views.append(item.constData());
    struct UiCallbacks {
      std::function<int(const char *, bool, char *, uint32_t)> password;
      std::function<int(const char *const *, uint32_t)> choose;
      std::shared_ptr<DesktopSecret> last;
      bool save = false;
      bool saveFailed = false;
    } ui;
    ui.password = [&](const char *archive, bool rejected, char *buffer, uint32_t capacity) {
      if (state->cancel.load()) return 0;
      const QString current = QFileInfo(QString::fromUtf8(archive)).fileName();
      std::shared_ptr<DesktopSecret> entered;
      bool save = false;
      QMetaObject::invokeMethod(this, [&] {
        if (closeAfterFinish_ || state->cancel.load()) return;
        status_->setText(QStringLiteral("等待密码：%1").arg(current));
        entered = askPassword(rejected, &save, current);
      }, Qt::BlockingQueuedConnection);
      if (!entered || state->cancel.load() || static_cast<uint32_t>(entered->bytes.size()) >= capacity) return 0;
      memcpy(buffer, entered->bytes.constData(), entered->bytes.size());
      buffer[entered->bytes.size()] = 0;
      ui.last = entered; ui.save = save;
      return 1;
    };
    ui.choose = [&](const char *const *paths, uint32_t count) {
      int decision = -2;
      QStringList choices;
      for (uint32_t i = 0; i < count; ++i) choices.append(QString::fromUtf8(paths[i]));
      QMetaObject::invokeMethod(this, [&] {
        if (closeAfterFinish_ || state->cancel.load()) return;
        QDialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("发现内层压缩包"));
        dialog.resize(520, 340);
        auto *layout = new QVBoxLayout(&dialog);
        layout->addWidget(new QLabel(QStringLiteral("选择继续解开的压缩包，或保留当前内容并停止。"), &dialog));
        auto *list = new QListWidget(&dialog);
        list->setObjectName(QStringLiteral("nestedChoiceList"));
        list->addItems(choices); list->setCurrentRow(0); layout->addWidget(list);
        auto *buttons = new QDialogButtonBox(&dialog);
    chineseButtons(buttons);
        auto *selected = buttons->addButton(QStringLiteral("解开选中包"), QDialogButtonBox::AcceptRole);
        auto *all = buttons->addButton(QStringLiteral("全部解开"), QDialogButtonBox::ActionRole);
        auto *stop = buttons->addButton(QStringLiteral("在此停止"), QDialogButtonBox::RejectRole);
        selected->setObjectName(QStringLiteral("continueNestedButton"));
        stop->setObjectName(QStringLiteral("stopNestedButton"));
        layout->addWidget(buttons);
        connect(selected, &QPushButton::clicked, &dialog, [&] { decision = list->currentRow(); dialog.accept(); });
        connect(all, &QPushButton::clicked, &dialog, [&] { decision = -3; dialog.accept(); });
        connect(stop, &QPushButton::clicked, &dialog, [&] { decision = -1; dialog.accept(); });
        dialog.exec();
      }, Qt::BlockingQueuedConnection);
      return state->cancel.load() ? -2 : decision;
    };
    try {
      if (!QDir().mkpath(dest)) result.code = ARCHIVER_ERR_IO;
      else {
        const QByteArray pathBytes = path.toUtf8();
        const QByteArray destBytes = dest.toUtf8();
        char message[65536] = {};
        ArchiverNestedOptions options = {};
        options.max_depth = static_cast<uint32_t>(depth);
        options.max_output_bytes = byteLimit;
        options.keep_intermediate = keep;
        options.all_branches = 1;
        options.user = &ui;
        options.password = [](const char *archive, int rejected, char *buffer, uint32_t capacity, void *user) {
          return static_cast<UiCallbacks *>(user)->password(archive, rejected != 0, buffer, capacity);
        };
        options.password_accepted = [](const char *password, void *user) {
          auto *ui = static_cast<UiCallbacks *>(user);
          if (ui->save && ui->last && ui->last->bytes == password && !savePassword(ui->last->bytes)) ui->saveFailed = true;
          ui->save = false;
        };
        if (askLayers) options.choose = [](const char *const *paths, uint32_t count, void *user) {
          return static_cast<UiCallbacks *>(user)->choose(paths, count);
        };
        ArchiverSourceCallback snapshot = [](const char *source, int numeric, void *user) {
          auto *result = static_cast<ExtractResult *>(user);
          result->numeric = numeric != 0;
          QFileInfo file(QString::fromUtf8(source));
          file.stat();
          if (!file.isSymLink() && !result->sources.contains(file)) result->sources.append(file);
        };
        result.code = archiver_extract_nested_with_sources(pathBytes.constData(), nullptr, destBytes.constData(),
            views.data(), static_cast<uint32_t>(views.size()), &options, reportProgress, state.get(),
            message, sizeof(message), deleteSource ? snapshot : nullptr, &result);
        result.detail = QString::fromUtf8(message);
        result.passwordSaveFailed = ui.saveFailed;
      }
    } catch (...) { result.code = ARCHIVER_ERR_IO; }
    wipeList(book);
    return result;
  }));
}

void MainWindow::refreshProgress() {
  if (!busy_ || !extracting_ || !work_ || work_->cancel.load()) return;
  const uint64_t total = work_->total.load();
  const uint64_t completed = work_->completed.load();
  if (total) {
    progress_->setRange(0, 1000);
    progress_->setValue(static_cast<int>(std::min<uint64_t>(1000, completed * 1000 / total)));
    status_->setText(QStringLiteral("正在解压… %1 / %2")
                         .arg(QLocale().formattedDataSize(completed), QLocale().formattedDataSize(total)));
  }
}

void MainWindow::cancelExtraction() {
  if (!busy_ || !extracting_ || !work_) return;
  work_->cancel.store(true);
  cancelButton_->setEnabled(false);
  status_->setText(QStringLiteral("正在取消，清理当前未完成的文件…"));
}

void MainWindow::showError(int result, const QString &detail) {
  const QString text = errorText(result, detail);
  status_->setText(text);
  QMessageBox dialog(QMessageBox::Warning, QStringLiteral("MilkZip"), text, QMessageBox::Ok, this);
  if (!detail.isEmpty()) dialog.setDetailedText(detail);
  dialog.exec();
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event) {
  const auto urls = event->mimeData()->urls();
  if (!busy_ && urls.size() == 1 && urls.first().isLocalFile()) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *event) {
  const auto urls = event->mimeData()->urls();
  if (!busy_ && urls.size() == 1 && urls.first().isLocalFile()) {
    event->acceptProposedAction();
    openPath(urls.first().toLocalFile());
  }
}

void MainWindow::closeEvent(QCloseEvent *event) {
  if (busy_) {
    closeAfterFinish_ = true;
    if (work_) work_->cancel.store(true);
    status_->setText(QStringLiteral("正在结束当前任务，完成清理后关闭窗口…"));
    event->ignore();
  } else {
    event->accept();
  }
}

void MainWindow::setupSidebar(QWidget *side) {
  side->setObjectName("sidebar");
  side->setFixedWidth(204);
  auto *column = new QVBoxLayout(side);
  auto *scroll = new QScrollArea;
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  scroll->setStyleSheet("QScrollArea, QWidget#places {background:#F8FAFC}");
  auto *places = new QWidget;
  places->setObjectName("places");
  scroll->setWidget(places);
  column->addWidget(scroll,1);
  auto *links = new QVBoxLayout(places);
  links->setContentsMargins(0,0,0,0);
  links->setSpacing(3);
  auto heading = [](QString text) {
    auto *label = new QLabel(text);
    label->setProperty("heading",true);
    return label;
  };
  links->addWidget(heading("快速位置"));
  auto add = [this,links](QString title,QString path) {
    if (path.isEmpty() || !QFileInfo(path).isDir()) return;
    auto *button = new QPushButton(commandIcon("dir"),title);
    button->setToolTip(path);
    links->addWidget(button);
    connect(button,&QPushButton::clicked,this,[this,path]{ if (!busy_) browseDirectory(path); });
  };
  add("主目录",QDir::homePath());
  add("桌面",QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
  add("下载",QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
  add("文档",QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
  for (const auto &drive : QDir::drives()) add(QDir::toNativeSeparators(drive.filePath()),drive.filePath());
  links->addSpacing(12);
  links->addWidget(heading("最近打开"));
  recentLayout_ = new QVBoxLayout;
  links->addLayout(recentLayout_);
  links->addStretch();
  auto *card = new QFrame;
  card->setObjectName("card");
  auto *options = new QVBoxLayout(card);
  options->addWidget(heading("解压选项"));
  remove_ = new QCheckBox("解压后删除原压缩包");
  remove_->setObjectName("deleteSourceCheck");
  options->addWidget(remove_);
  removeMode_ = new QComboBox;
  removeMode_->setObjectName("deleteSourceModeCombo");
  removeMode_->addItems({"移至回收站","立即彻底删除"});
  options->addWidget(removeMode_);
  column->addWidget(card);
#ifndef ARCHIVER_TEST_MODE
  if (!QStandardPaths::isTestModeEnabled() && !qEnvironmentVariableIsSet("ARCHIVER_TEST_MODE")) {
    settings_ = std::make_unique<QSettings>("MilkZip","MilkZip");
    recent_ = settings_->value("recent").toStringList();
    remove_->setChecked(settings_->value("deleteSource",false).toBool());
    removeMode_->setCurrentIndex(settings_->value("permanent",false).toBool() ? 1 : 0);
  }
#endif
  removeMode_->setEnabled(remove_->isChecked());
  connect(remove_,&QCheckBox::toggled,this,[this](bool checked){
    removeMode_->setEnabled(checked && !busy_);
    if (settings_) settings_->setValue("deleteSource",checked);
  });
  connect(removeMode_,&QComboBox::currentIndexChanged,this,[this](int index){
    if (settings_) settings_->setValue("permanent",index == 1);
  });
  updateRecent();
}

void MainWindow::updateRecent() {
  while (recentLayout_->count()) {
    auto *item = recentLayout_->takeAt(0);
    item->widget()->deleteLater();
    delete item;
  }
  recent_.removeDuplicates();
  recent_.removeIf([](const QString &path){ return !QFileInfo(path).isFile(); });
  recent_ = recent_.mid(0,6);
  if (settings_) settings_->setValue("recent",recent_);
  for (const auto &path : std::as_const(recent_)) {
    auto *button = new QPushButton(commandIcon("package"),
        fontMetrics().elidedText(QFileInfo(path).fileName(),Qt::ElideMiddle,120).replace("&","&&"));
    button->setToolTip(path);
    recentLayout_->addWidget(button);
    connect(button,&QPushButton::clicked,this,[this,path]{
      if (QFileInfo(path).isFile()) openPath(path);
      else updateRecent();
    });
  }
  if (recent_.isEmpty()) recentLayout_->addWidget(new QLabel("  暂无记录"));
}

QString MainWindow::selectedSource() const {
  if (archive_) return archivePath_;
  const auto *entry = model_->rowAt(table_->currentIndex().row());
  return entry && !entry->directory && table_->selectionModel()->isSelected(table_->currentIndex())
      ? entry->path : QString();
}

void MainWindow::updateCommands() {
  const bool ready = !busy_ && !selectedSource().isEmpty();
  quick_->setEnabled(ready);
  extractButton_->setEnabled(ready);
}

void MainWindow::setupActions() {
  connect(table_->selectionModel(),&QItemSelectionModel::selectionChanged,this,&MainWindow::updateCommands);
  connect(table_->selectionModel(),&QItemSelectionModel::currentChanged,this,&MainWindow::updateCommands);
  connect(model_,&QAbstractItemModel::modelReset,this,&MainWindow::updateCommands);
  connect(quick_,&QPushButton::clicked,this,[this]{ quickExtract(selectedSource()); });
  for (const auto &key : {QKeySequence(Qt::Key_Backspace),QKeySequence(Qt::ALT | Qt::Key_Up)}) {
    auto *shortcut = new QShortcut(key,this);
    auto enable = [this,shortcut]{ shortcut->setEnabled(!filter_->hasFocus() && !pathBar_->hasFocus()); };
    connect(qApp,&QApplication::focusChanged,this,enable);
    connect(shortcut,&QShortcut::activated,this,&MainWindow::goUp);
  }
  connect(new QShortcut(QKeySequence("Ctrl+F"),this),&QShortcut::activated,this,[this]{
    filter_->setFocus(); filter_->selectAll();
  });
  connect(new QShortcut(Qt::Key_Escape,this),&QShortcut::activated,filter_,&QLineEdit::clear);
  table_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(table_,&QWidget::customContextMenuRequested,this,[this](QPoint point){
    if (busy_) return;
    const auto index = table_->indexAt(point);
    if (index.isValid())
      table_->selectionModel()->setCurrentIndex(index,QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    const auto *entry = model_->rowAt(index.row());
    QMenu menu(this);
    if (insideArchive_) {
      if (entry && entry->directory)
        menu.addAction("进入文件夹",this,[this,index]{ activateRow(index); });
      menu.addAction("一键脱壳解压全包",quick_,&QPushButton::click);
      menu.addAction("解压到指定目录…",extractButton_,&QPushButton::click);
      menu.addAction("测试压缩包",this,&MainWindow::testArchive);
      menu.addAction("查看压缩包信息",this,&MainWindow::showInfo);
      menu.addAction("返回上一级",this,&MainWindow::goUp);
    } else {
      if (entry) {
        const auto path = entry->path;
        if (entry->directory) menu.addAction("打开文件夹",this,[this,path]{ browseDirectory(path); });
        else {
          menu.addAction("打开查看压缩包内容",this,[this,path]{ openPath(path); });
          menu.addAction("一键解压到同名文件夹（自动脱壳）",this,[this,path]{ quickExtract(path); });
          menu.addAction("解压到指定目录…",extractButton_,&QPushButton::click);
          menu.addAction("添加到 ZIP…",this,[this,path]{ createZip({path}); });
        }
        menu.addAction("在系统文件管理器中显示",this,[path]{
          QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
        });
        menu.addSeparator();
      }
      menu.addAction("刷新\tF5",this,[this]{ browseDirectory(directory_); });
    }
    menu.exec(table_->viewport()->mapToGlobal(point));
  });
}
