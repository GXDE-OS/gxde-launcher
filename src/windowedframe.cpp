/*
 * Copyright (C) 2017 ~ 2018 Deepin Technology Co., Ltd.
 *
 * Author:     rekols <rekols@foxmail.com>
 *
 * Maintainer: rekols <rekols@foxmail.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "windowedframe.h"
#include "widgets/hseparator.h"
#include "widgets/viewtransition.h"
#include "global_util/util.h"

#if (DTK_VERSION >= DTK_VERSION_CHECK(2, 0, 8, 0))
#include <DDBusSender>
#else
#include <QProcess>
#endif

#include <ddialog.h>
#include <dapplication.h>

#include <QApplication>
#include <QHBoxLayout>
#include <QClipboard>
#include <QScrollBar>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QEvent>
#include <QTimer>
#include <QDebug>
#include <DWindowManagerHelper>
#include <DForeignWindow>
#include <qpa/qplatformwindow.h>

#include <LayerShellQt/Window>

#include "wayland/layershell_styler.h"
#include "global_util/dockgeometry.h"

#define DOCK_TOP        0
#define DOCK_RIGHT      1
#define DOCK_BOTTOM     2
#define DOCK_LEFT       3

#define DOCK_FASHION    0
#define DOCK_EFFICIENT  1

#define FRAME_HEIGHT    502

extern const QPoint widgetRelativeOffset(const QWidget * const self, const QWidget *w);

QT_BEGIN_NAMESPACE
void qt_blurImage(QPainter *painter, QImage &image, qreal radius, bool quality,
                  bool alphaOnly, int transposed = 0);
QT_END_NAMESPACE

namespace {
// the dark dock flyouts of the V23 and V20 modes: a rounded panel with a
// shadow around it, kept off the dock and the screen edges
constexpr int kFlyoutShadowMargin = 10;
constexpr int kFlyoutShadowBlur = 6;
constexpr int kFlyoutShadowOffset = 2;
constexpr int kFlyoutRadius = 8;
constexpr int kFlyoutGap = 10;
}

WindowedFrame::WindowedFrame(QWidget *parent)
    : DBlurEffectWidget(parent)
    , m_dockInter(new DBusDock(this))
    , m_menuWorker(new MenuWorker(this))
    , m_eventFilter(new SharedEventFilter(this))
    , m_windowHandle(this, this)
    , m_wmHelper(DWindowManagerHelper::instance())
    , m_appsManager(AppsManager::instance())
    , m_appsView(new AppListView)
    , m_appsModel(new AppsListModel(AppsListModel::Custom))
    , m_searchModel(new AppsListModel(AppsListModel::Search))
    , m_searchWidget(new SearchLineEdit)
    , m_rightBar(new MiniFrameRightBar)
    , m_switchBtn(new MiniFrameSwitchBtn)
    , m_tipsLabel(new QLabel(this))
    , m_delayHideTimer(new QTimer)
    , m_autoScrollTimer(new QTimer)
    , m_leaveTimer(new QTimer(this))
    , m_appearanceInter(new Appearance("com.deepin.daemon.Appearance", "/com/deepin/daemon/Appearance", QDBusConnection::sessionBus(), this))
    , m_displayMode(All)
    , m_focusPos(LeftTop)
{
    setMaskColor(DBlurEffectWidget::DarkColor);
    setBlendMode(DBlurEffectWidget::InWindowBlend);

    m_appearanceInter->setSync(false, false);

    if (DApplication::isWayland()) {
        // The launcher owns the KDE blur protocol resource so it can release
        // it before layer-shell destroys and recreates the wl_surface.
        setBlurEnabled(false);
        setAttribute(Qt::WA_TranslucentBackground);
    } else {
        m_windowHandle.setShadowRadius(60);
        m_windowHandle.setBorderWidth(0);
        m_windowHandle.setShadowOffset(QPoint(0, -1));
        m_windowHandle.setEnableBlurWindow(true);
        m_windowHandle.setTranslucentBackground(false);
    }

    m_appsView->setModel(m_appsModel);
    m_appsView->setItemDelegate(new AppListDelegate);

    m_appsView->installEventFilter(m_eventFilter);
    m_searchWidget->installEventFilter(m_eventFilter);
    m_switchBtn->installEventFilter(m_eventFilter);

    m_tipsLabel->setAlignment(Qt::AlignCenter);
    m_tipsLabel->setFixedSize(500, 50);
    m_tipsLabel->setVisible(false);
    m_tipsLabel->setStyleSheet("color:rgba(238, 238, 238, .6);"
                               "font-size:22px;");

    m_delayHideTimer->setInterval(200);
    m_delayHideTimer->setSingleShot(true);

    m_leaveTimer->setInterval(ViewTransition::LeaveDuration);
    m_leaveTimer->setSingleShot(true);

    m_autoScrollTimer->setInterval(DLauncher::APPS_AREA_AUTO_SCROLL_TIMER);
    m_autoScrollTimer->setSingleShot(false);

    m_rightBar->installEventFilter(m_eventFilter);
    m_rightBar->installEventFilter(this);

    m_searchWidget->setFixedWidth(290);

    QHBoxLayout *searchLayout = new QHBoxLayout;
    searchLayout->addSpacing(10);
    searchLayout->addWidget(m_searchWidget);
    searchLayout->addSpacing(10);

    QHBoxLayout *appsLayout = new QHBoxLayout;
    appsLayout->addSpacing(10);
    appsLayout->addWidget(m_appsView);
    appsLayout->addSpacing(10);

    QHBoxLayout *switchLayout = new QHBoxLayout;
    switchLayout->addSpacing(10);
    switchLayout->addWidget(m_switchBtn);
    switchLayout->addSpacing(10);

    QVBoxLayout *containLayout = new QVBoxLayout;
    containLayout->setSpacing(0);
    containLayout->setContentsMargins(0, 0, 0, 0);

    containLayout->addSpacing(10);
    containLayout->addLayout(searchLayout);
    containLayout->addSpacing(10);
    containLayout->addWidget(new HSeparator);
    containLayout->addSpacing(4);
    containLayout->addLayout(appsLayout);
    containLayout->addLayout(switchLayout);
    containLayout->addSpacing(15);

    m_leftWidget = new QWidget;
    m_leftWidget->setLayout(containLayout);
    m_leftWidget->setFixedWidth(320);

    QHBoxLayout *mainLayout = new QHBoxLayout(this);
    mainLayout->addWidget(m_leftWidget);
    mainLayout->addWidget(m_rightBar);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    setWindowFlags(Qt::X11BypassWindowManagerHint | Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setFocusPolicy(Qt::ClickFocus);
    setFixedHeight(FRAME_HEIGHT);
    setObjectName("MiniFrame");
    setStyleSheet(getQssFromFile(":/skin/qss/miniframe.qss"));

    initAnchoredCornor();
    installEventFilter(m_eventFilter);

    // auto scroll when drag to app list box border
    connect(m_appsView, &AppListView::requestScrollStop, m_autoScrollTimer, &QTimer::stop);
    connect(m_autoScrollTimer, &QTimer::timeout, [this] {
        m_appsView->verticalScrollBar()->setValue(m_appsView->verticalScrollBar()->value() + m_autoScrollStep);
    });
    connect(m_appsView, &AppListView::requestScrollUp, [this] {
        m_autoScrollStep = -DLauncher::APPS_AREA_AUTO_SCROLL_STEP;
        if (!m_autoScrollTimer->isActive())
            m_autoScrollTimer->start();
    });
    connect(m_appsView, &AppListView::requestScrollDown, [this] {
        m_autoScrollStep = DLauncher::APPS_AREA_AUTO_SCROLL_STEP;
        if (!m_autoScrollTimer->isActive())
            m_autoScrollTimer->start();
    });

    connect(m_rightBar, &MiniFrameRightBar::modeToggleBtnClicked, this, &WindowedFrame::onToggleFullScreen);
    connect(m_rightBar, &MiniFrameRightBar::requestFrameHide, this, &WindowedFrame::hideLauncher, Qt::QueuedConnection);

    connect(m_wmHelper, &DWindowManagerHelper::hasCompositeChanged, this, &WindowedFrame::onWMCompositeChanged);
    connect(m_searchWidget, &SearchLineEdit::textChanged, this, &WindowedFrame::searchText, Qt::QueuedConnection);
    connect(m_menuWorker.get(), &MenuWorker::unInstallApp, this, static_cast<void (WindowedFrame::*)(const QModelIndex &)>(&WindowedFrame::uninstallApp));
    connect(m_menuWorker.get(), &MenuWorker::menuAccepted, m_delayHideTimer, static_cast<void (QTimer::*)()>(&QTimer::start));
    connect(m_menuWorker.get(), &MenuWorker::appLaunched, this, &WindowedFrame::hideLauncher, Qt::QueuedConnection);

    connect(m_appsView, &QListView::clicked, m_appsManager, &AppsManager::launchApp, Qt::QueuedConnection);
    connect(m_appsView, &QListView::clicked, this, &WindowedFrame::hideLauncher, Qt::QueuedConnection);
    connect(m_appsView, &QListView::entered, m_appsView, &AppListView::setCurrentIndex, Qt::QueuedConnection);
    connect(m_appsView, &AppListView::popupMenuRequested, m_menuWorker.get(), &MenuWorker::showMenuByAppItem);
    connect(m_appsView, &AppListView::requestSwitchToCategory, this, &WindowedFrame::switchToCategory);

    connect(m_appsView, &AppListView::requestEnter, m_appsModel, &AppsListModel::setDrawBackground);
    connect(m_appsView, &AppListView::requestEnter, m_searchModel, &AppsListModel::setDrawBackground);

    connect(m_appsManager, &AppsManager::requestTips, this, &WindowedFrame::showTips);
    connect(m_appsManager, &AppsManager::requestHideTips, this, &WindowedFrame::hideTips);
    connect(m_switchBtn, &QPushButton::clicked, this, &WindowedFrame::onSwitchBtnClicked);
    connect(m_delayHideTimer, &QTimer::timeout, this, &WindowedFrame::prepareHideLauncher, Qt::QueuedConnection);
    connect(m_leaveTimer, &QTimer::timeout, this, &WindowedFrame::hideLauncherNow);

    connect(m_appearanceInter, &Appearance::OpacityChanged, this, &WindowedFrame::onOpacityChanged);

    QTimer::singleShot(1, this, &WindowedFrame::onWMCompositeChanged);
    onOpacityChanged(m_appearanceInter->opacity());

    m_switchBtn->updateStatus(All);

    if (DApplication::isWayland()) {
        setWindowFlag(Qt::FramelessWindowHint, true);
    }
}

WindowedFrame::~WindowedFrame()
{
    if (DApplication::isWayland()) {
        Wayland::LayerShellStyler::clear(windowHandle());
    }
    m_eventFilter->deleteLater();
}

void WindowedFrame::setTargetScreen(QScreen *screen,
                                    const QRect &dockGeometry)
{
    if (!screen)
        screen = qApp->primaryScreen();

    if (m_targetGeometryConnection)
        disconnect(m_targetGeometryConnection);

    m_targetScreen = screen;
    m_targetDockGeometry = dockGeometry;

    if (!screen)
        return;

    setScreen(screen);
    if (windowHandle())
        windowHandle()->setScreen(screen);

    m_targetGeometryConnection = connect(
        screen, &QScreen::geometryChanged,
        this, &WindowedFrame::adjustPosition);
}

QScreen *WindowedFrame::targetScreen() const
{
    return m_targetScreen ? m_targetScreen.data() : qApp->primaryScreen();
}

QRect WindowedFrame::rawDockGeometry() const
{
    if (m_targetScreen && m_targetDockGeometry.isValid())
        return m_targetDockGeometry;

    QRect rect = QRect(m_dockInter->frontendRect());
    if (!rect.isValid())
        rect = DockGeometry::currentDockGeometry();
    return rect;
}

QRect WindowedFrame::logicalDockGeometry() const
{
    return DockGeometry::toTargetScreen(
        rawDockGeometry(), targetScreen(), m_dockInter->position(),
        m_targetScreen && m_targetDockGeometry.isValid());
}

void WindowedFrame::showLauncher()
{
    // 退场动画中再次打开：窗口还在，恢复内容即可
    if (cancelLeaveAnimation())
        return;

    if (visible() || m_delayHideTimer->isActive())
        return;

    // 上次启动应用记录的使用次数/排序在启动器隐藏后再生效
    m_appsManager->applyPendingUserInfoRefresh();

    m_searchWidget->clear();
    qApp->processEvents();

    // force refresh
    if (!m_appsManager->isVaild()) {
        m_appsManager->refreshAllList();
    }

    updateFlyoutStyle();
    adjustSize(); // right widget need calculate width based on font

    if (QScreen *screen = targetScreen()) {
        setScreen(screen);
        if (windowHandle())
            windowHandle()->setScreen(screen);
    }

    if (DApplication::isWayland()) {
        createWinId();
        setupLayerShell();
        adjustPosition();
        show();
        applyFlyoutBlur();
    } else {
        adjustPosition();
        show();
        applyFlyoutBlur();
    }

    connect(m_dockInter, &DBusDock::FrontendRectChanged, this, &WindowedFrame::adjustPosition, Qt::UniqueConnection);
}

void WindowedFrame::playEnterAnimation()
{
    ViewTransition::enter(m_leftWidget);
    ViewTransition::enter(m_rightBar);
}

void WindowedFrame::hideLauncher()
{
    if (!visible()) {
        return;
    }

    m_delayHideTimer->stop();

    // 先播放退场动画，结束后再真正隐藏窗口
    ViewTransition::leave(m_leftWidget);
    ViewTransition::leave(m_rightBar);
    m_leaveTimer->start();
}

void WindowedFrame::hideLauncherNow()
{
    if (!isVisible()) {
        return;
    }

    m_leaveTimer->stop();
    m_delayHideTimer->stop();

    disconnect(m_dockInter, &DBusDock::FrontendRectChanged, this, &WindowedFrame::adjustPosition);

    if (DApplication::isWayland()) {
        Wayland::LayerShellStyler::clear(windowHandle());
    }
    hide();

    // clean all state
    recoveryAll();
}

bool WindowedFrame::cancelLeaveAnimation()
{
    if (!m_leaveTimer->isActive())
        return false;

    m_leaveTimer->stop();
    ViewTransition::cancel(m_leftWidget);
    ViewTransition::cancel(m_rightBar);
    return true;
}

bool WindowedFrame::visible()
{
    // 退场动画期间窗口还在，但对外已经算作隐藏，这样再次打开可以打断退场
    return isVisible() && !m_leaveTimer->isActive();
}

void WindowedFrame::moveCurrentSelectApp(const int key)
{
    if (m_appsView->model() == m_searchModel && m_focusPos == Search) {
        m_appsView->setCurrentIndex(m_appsView->model()->index(0, 0));
        m_appsView->setFocus();
        m_focusPos = LeftTop;
        return;
    }

    const QModelIndex currentIdx = m_appsView->currentIndex();
    QModelIndex targetIndex;

    const int row = currentIdx.row();

    switch (key) {
    case Qt::Key_Tab:
        if (m_focusPos == LeftTop) {
            m_focusPos = LeftBottom;
        }
        else if (m_focusPos == LeftBottom) {
            m_focusPos = Right;
            m_rightBar->setCurrentIndex(0);
        }
        else {
            m_focusPos = LeftTop;
        }
        break;
    case Qt::Key_Backtab: {
        if (m_focusPos == LeftTop) {
            m_focusPos = Right;
        }
        else if (m_focusPos == LeftBottom) {
            m_focusPos = LeftTop;
            m_rightBar->setCurrentIndex(0);
        }
        else {
            m_focusPos = LeftBottom;
        }
        break;
    }
    case Qt::Key_Up: {
        if (m_focusPos == LeftTop) {
            targetIndex = currentIdx.sibling(row - 1, 0);
        } else if (m_focusPos == LeftBottom) {

        } else {
            m_rightBar->moveUp();
        }
        break;
    }
    case Qt::Key_Down: {
        if (m_focusPos == LeftTop) {
            targetIndex = currentIdx.sibling(row + 1, 0);
        } else if (m_focusPos == LeftBottom) {

        } else {
            m_rightBar->moveDown();
        }
        break;
    }
    case Qt::Key_Left: {
        if (m_focusPos == Right) {
            m_focusPos  = LeftTop;
            targetIndex = currentIdx.sibling(row + 1, 0);
        }
        break;
    }
    case Qt::Key_Right: {
        if (m_focusPos == LeftTop || m_focusPos == LeftBottom) {
            m_focusPos = Right;
            m_rightBar->setCurrentIndex(0);
        }
        break;
    }
    default:
        break;
    }

    if (m_focusPos == LeftTop) {
        m_appsModel->setDrawBackground(true);
        m_searchModel->setDrawBackground(true);
        m_rightBar->setCurrentCheck(false);
        m_switchBtn->setChecked(false);
        m_appsView->setFocus();
    } else if (m_focusPos == LeftBottom) {
        m_appsView->setCurrentIndex(QModelIndex());
        m_rightBar->setCurrentCheck(false);
        m_switchBtn->setChecked(true);
        m_switchBtn->setFocus();
        return;
    } else {
        m_appsView->setCurrentIndex(QModelIndex());
        m_switchBtn->setChecked(false);
        m_rightBar->setCurrentCheck(true);
        m_rightBar->setFocus();
        return;
    }

    if (!currentIdx.isValid() || !targetIndex.isValid()) {
        targetIndex = m_appsView->model()->index(0, 0);
    }

    // Hover conflict with the mouse, temporarily blocking the signal
    m_appsView->blockSignals(true);
    m_appsView->setCurrentIndex(targetIndex);
    m_appsView->blockSignals(false);
}

void WindowedFrame::appendToSearchEdit(const char ch)
{
    m_searchWidget->setFocus(Qt::MouseFocusReason);

    // -1 means backspace key pressed
    if (ch == -1) {
        m_searchWidget->backspace();
        return;
    }

    if (!m_searchWidget->selectedText().isEmpty()) {
        m_searchWidget->backspace();
    }

    m_searchWidget->setText(m_searchWidget->text() + ch);
}

void WindowedFrame::launchCurrentApp()
{
    if (m_focusPos == Right) {
        m_rightBar->execCurrent();
        return;
    } else if (m_focusPos == LeftBottom) {
        m_switchBtn->click();
        m_switchBtn->setChecked(true);
        return;
    }

    if (m_displayMode == Category && m_appsModel->category() == AppsListModel::Category) {
        switchToCategory(m_appsView->currentIndex());
        return;
    }

    const QModelIndex currentIdx = m_appsView->currentIndex();

    if (currentIdx.isValid() && currentIdx.model() == m_appsView->model()) {
        m_appsManager->launchApp(currentIdx);
    } else {
        m_appsManager->launchApp(m_appsView->model()->index(0, 0));
    }

    hideLauncher();
}

void WindowedFrame::showContextMenu()
{
    const QModelIndex currentIndex = m_appsView->currentIndex();
    if (!currentIndex.isValid() || currentIndex.model() != m_appsView->model())
        return;

    const auto *model = qobject_cast<const AppsListModel *>(m_appsView->model());
    if (!model || model->category() == AppsListModel::Category)
        return;

    m_appsView->showContextMenuForIndex(currentIndex);
}

void WindowedFrame::uninstallApp(const QString &appKey)
{
    uninstallApp(m_appsModel->indexAt(appKey));
}

void WindowedFrame::uninstallApp(const QModelIndex &context)
{
    static bool UNINSTALL_DIALOG_SHOWN = false;

    if (UNINSTALL_DIALOG_SHOWN) {
        return;
    }

    UNINSTALL_DIALOG_SHOWN = true;

    const QString appKey = context.data(AppsListModel::AppKeyRole).toString();


        m_appsManager->uninstallApp(appKey);


    // hide frame
    QTimer::singleShot(1, this, &WindowedFrame::hideLauncher);

    UNINSTALL_DIALOG_SHOWN = false;
}

bool WindowedFrame::windowDeactiveEvent()
{
    if (DApplication::isWayland()) {
        if (!m_menuWorker->isMenuShown() && !m_delayHideTimer->isActive()) {
            hideLauncher();
        }
        return false;
    }

    return false;
}

void WindowedFrame::switchToCategory(const QModelIndex &index)
{
    const AppsListModel::AppCategory category = index.data(AppsListModel::AppCategoryRole).value<AppsListModel::AppCategory>();

    m_appsView->stopScrolling();
    ViewTransition::run(m_appsView, ViewTransition::Forward, [this, category] {
        m_appsView->setModel(m_appsModel);
        m_appsView->setCurrentIndex(QModelIndex());
        m_appsModel->setCategory(category);
    });
}

QPainterPath WindowedFrame::getCornerPath(AnchoredCornor direction)
{
    const QRect rect = this->rect();
    const QPoint topLeft = rect.topLeft();
    const QPoint topRight = rect.topRight();
    const QPoint bottomLeft = rect.bottomLeft();
    const QPoint bottomRight = rect.bottomRight();

    QPainterPath path;

    switch (direction) {
    case TopLeft:
        path.moveTo(topLeft.x() + m_radius, topLeft.y());
        path.lineTo(topRight.x(), topRight.y());
        path.lineTo(bottomRight.x(), bottomRight.y());
        path.lineTo(bottomLeft.x(), bottomLeft.y());
        path.arcTo(topLeft.x(), topLeft.y(), m_radius * 2, m_radius * 2, -180, -90);
        break;

    case TopRight:
        path.moveTo(topLeft.x(), topLeft.y());
        path.lineTo(topRight.x() - m_radius, topRight.y());
        path.arcTo(topRight.x() - m_radius * 2, topRight.y(), m_radius * 2, m_radius * 2, 90, -90);
        path.lineTo(bottomRight.x(), bottomRight.y());
        path.lineTo(bottomLeft.x(), bottomLeft.y());
        break;

    case BottomLeft:
        path.moveTo(topLeft.x(), topLeft.y());
        path.lineTo(topRight.x(), topRight.y());
        path.lineTo(bottomRight.x(), bottomRight.y());
        path.lineTo(bottomLeft.x() + m_radius, bottomLeft.y());
        path.arcTo(bottomLeft.x(), bottomLeft.y() - m_radius * 2, m_radius * 2, m_radius * 2, -90, -90);
        break;

    case BottomRight:
        path.moveTo(topLeft.x(), topLeft.y());
        path.lineTo(topRight.x(), topRight.y());
        path.lineTo(bottomRight.x(), bottomRight.y() - m_radius);
        path.arcTo(bottomRight.x() - m_radius * 2, bottomRight.y() - m_radius * 2, m_radius * 2, m_radius * 2, 0, -90);
        path.lineTo(bottomLeft.x(), bottomLeft.y());
        break;
    default:;
    }

    return path;
}

void WindowedFrame::mousePressEvent(QMouseEvent *e)
{
    QWidget::mousePressEvent(e);

    // PM don't want auto-hide when click WindowedFrame blank area.
//    if (e->button() == Qt::LeftButton) {
//        hideLauncher();
//    }
}

void WindowedFrame::keyPressEvent(QKeyEvent *e)
{
    QWidget::keyPressEvent(e);

    if (e->key() == Qt::Key_Escape) {
        hideLauncher();
    } else if (e->key() == Qt::Key_V &&
               e->modifiers().testFlag(Qt::ControlModifier)) {
        const QString &clipboardText = QApplication::clipboard()->text();

        // support Ctrl+V shortcuts.
        if (!clipboardText.isEmpty()) {
            m_searchWidget->setText(clipboardText);
            m_searchWidget->setFocus();
        }
    }
}

void WindowedFrame::showEvent(QShowEvent *e)
{
    QWidget::showEvent(e);

    QTimer::singleShot(1, this, [this] () {
        raise();
        activateWindow();
        setFocus();
        emit visibleChanged(true);
    });
}

void WindowedFrame::hideEvent(QHideEvent *e)
{
    QWidget::hideEvent(e);

    m_appsManager->applyPendingUserInfoRefresh();

    QTimer::singleShot(1, this, [=] { emit visibleChanged(false); });
}

void WindowedFrame::enterEvent(QEnterEvent *e)
{
    QWidget::enterEvent(e);

    m_delayHideTimer->stop();

    raise();
    activateWindow();
    setFocus();
}

void WindowedFrame::paintEvent(QPaintEvent *e)
{
    if (m_flyout) {
        paintFlyout();
        return;
    }

    if (DApplication::isWayland()) {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);

        const int r = 5;
        QPainterPath path;
        path.addRoundedRect(rect(), r, r);
        p.setClipPath(path);

        p.fillRect(rect(), QColor(0, 0, 0, m_appearanceInter->opacity() * 255));
        return;
    }

    DBlurEffectWidget::paintEvent(e);
}

void WindowedFrame::inputMethodEvent(QInputMethodEvent *e)
{
    if (!e->commitString().isEmpty()) {
        m_searchWidget->setText(e->commitString());
        m_searchWidget->setFocus();
    }

    QWidget::inputMethodEvent(e);
}

QVariant WindowedFrame::inputMethodQuery(Qt::InputMethodQuery prop) const
{
    switch (prop) {
    case Qt::ImEnabled:
        return true;
    case Qt::ImCursorRectangle:
        return widgetRelativeOffset(this, m_searchWidget);
    default: ;
    }

    return QWidget::inputMethodQuery(prop);
}

void WindowedFrame::regionMonitorPoint(const QPoint &point)
{
    auto windowList = DWindowManagerHelper::instance()->currentWorkspaceWindows();
    for (auto window : windowList) {
        if (window->handle()->geometry().contains(point)) {
            if (window->wmClass() == "onboard") return;
        }
    }

    if (!windowHandle()->handle()->geometry().contains(point)) {
        if (m_menuWorker->isMenuShown() && m_menuWorker->menuGeometry().contains(point)) {
            return;
        }
        hideLauncher();
    }
}

bool WindowedFrame::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_rightBar && event->type() == QEvent::Resize) {
        const int margin = flyoutMargin();
        setFixedSize(m_leftWidget->width() + m_rightBar->width() + margin * 2,
                     FRAME_HEIGHT + margin * 2);
    }

    return QWidget::eventFilter(watched, event);
}

void WindowedFrame::resizeEvent(QResizeEvent *event)
{
    QTimer::singleShot(0, this, [=] {
        initAnchoredCornor();
        if (m_flyout) {
            if (isVisible())
                applyFlyoutBlur();
            return;
        }
        m_cornerPath = getCornerPath(m_anchoredCornor);
        m_windowHandle.setClipPath(m_cornerPath);
    });

    return DBlurEffectWidget::resizeEvent(event);
}

void WindowedFrame::initAnchoredCornor()
{
    if (m_dockInter->displayMode() == DOCK_EFFICIENT && m_wmHelper->hasComposite()) {

        const int dockPos = m_dockInter->position();

        switch (dockPos) {
        case DOCK_TOP:
            m_anchoredCornor = BottomRight;
            break;
        case DOCK_BOTTOM:
            m_anchoredCornor = TopRight;
            break;
        case DOCK_LEFT:
            m_anchoredCornor = BottomRight;
            break;
        case DOCK_RIGHT:
            m_anchoredCornor = BottomLeft;
            break;
        }

    } else {
        m_anchoredCornor = Normal;
    }

    update();
}

void WindowedFrame::adjustPosition()
{
    const int dockPos = m_dockInter->position();
    const QRect dockRect = logicalDockGeometry();

    const int dockSpacing = 0;
    const int screenSpacing = 0;
    const auto &s = size();
    QPoint p;

    if (m_flyout) {
        // the panel lies kFlyoutGap off the dock, and off the screen edge
        // that the launcher item is at, like a dock flyout
        QScreen *screen = targetScreen();
        const QRect screenRect = screen
            ? screen->geometry()
            : qApp->primaryScreen()->geometry();
        const int offset = kFlyoutGap - flyoutMargin();

        switch (dockPos) {
        case DOCK_TOP:
            p = QPoint(screenRect.left() + offset, dockRect.bottom() + offset + 1);
            break;
        case DOCK_BOTTOM:
            p = QPoint(screenRect.left() + offset, dockRect.top() - s.height() - offset);
            break;
        case DOCK_LEFT:
            p = QPoint(dockRect.right() + offset + 1, screenRect.top() + offset);
            break;
        case DOCK_RIGHT:
            p = QPoint(dockRect.left() - s.width() - offset, screenRect.top() + offset);
            break;
        default:
            Q_UNREACHABLE_IMPL();
        }
    }
    // extra spacing for efficient mode
    else if (m_dockInter->displayMode() == DOCK_EFFICIENT) {
        QScreen *screen = targetScreen();
        const QRect screenRect = screen
            ? screen->geometry()
            : qApp->primaryScreen()->geometry();

        switch (dockPos) {
        case DOCK_TOP:
            p = QPoint(screenRect.left() + screenSpacing, dockRect.bottom() + dockSpacing + 1);
            break;
        case DOCK_BOTTOM:
            p = QPoint(screenRect.left() + screenSpacing, dockRect.top() - s.height() - dockSpacing + 1);
            break;
        case DOCK_LEFT:
            p = QPoint(dockRect.right() + dockSpacing + 1, screenRect.top() + screenSpacing);
            break;
        case DOCK_RIGHT:
            p = QPoint(dockRect.left() - s.width() - dockSpacing + 1, screenRect.top() + screenSpacing);
            break;
        default:
            Q_UNREACHABLE_IMPL();
        }
    } else {
        switch (dockPos) {
        case DOCK_TOP:
            p = QPoint(dockRect.left(), dockRect.bottom() + dockSpacing + 1);
            break;
        case DOCK_BOTTOM:
            p = QPoint(dockRect.left(), dockRect.top() - s.height() - dockSpacing);
            break;
        case DOCK_LEFT:
            p = QPoint(dockRect.right() + dockSpacing + 1, dockRect.top());
            break;
        case DOCK_RIGHT:
            p = QPoint(dockRect.left() - s.width() - dockSpacing, dockRect.top());
            break;
        default:
            Q_UNREACHABLE_IMPL();
        }
    }

    initAnchoredCornor();

    if (DApplication::isWayland()) {
        QWindow *win = windowHandle();
        if (!win) win = window()->windowHandle();
        if (win) {
            if (LayerShellQt::Window *lsWin = LayerShellQt::Window::get(win)) {
                LayerShellQt::Window::Anchors anchors(LayerShellQt::Window::AnchorTop);
                anchors |= LayerShellQt::Window::AnchorLeft;
                lsWin->setAnchors(anchors);
                // p is relative to the full QScreen geometry.  Ignore other
                // layer surfaces' exclusive zones so a top panel does not
                // shift the layer-shell origin and apply its height a second
                // time to the launcher position.
                lsWin->setExclusiveZone(-1);
                lsWin->setLayer(LayerShellQt::Window::LayerTop);
                lsWin->setScreenConfiguration(
                    LayerShellQt::Window::ScreenFromQWindow);
                lsWin->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityOnDemand);
                QScreen *screen = targetScreen();
                const QPoint local = screen
                    ? p - screen->geometry().topLeft()
                    : p;
                lsWin->setMargins(QMargins(local.x(), local.y(), 0, 0));
                return;
            }
        }
    }

    move(p);
}

void WindowedFrame::setupLayerShell()
{
    if (!DApplication::isWayland())
        return;

    QWindow *win = windowHandle();
    if (!win) win = window()->windowHandle();
    if (!win) return;

    if (LayerShellQt::Window *lsWin = LayerShellQt::Window::get(win)) {
        LayerShellQt::Window::Anchors anchors(LayerShellQt::Window::AnchorTop);
        anchors |= LayerShellQt::Window::AnchorLeft;
        lsWin->setAnchors(anchors);
        lsWin->setExclusiveZone(-1);
        lsWin->setLayer(LayerShellQt::Window::LayerTop);
        lsWin->setScreenConfiguration(
            LayerShellQt::Window::ScreenFromQWindow);
        lsWin->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityOnDemand);
    }
}

void WindowedFrame::onToggleFullScreen()
{
#if (DTK_VERSION >= DTK_VERSION_CHECK(2, 0, 8, 0))
    DDBusSender()
            .service("com.deepin.dde.daemon.Launcher")
            .interface("com.deepin.dde.daemon.Launcher")
            .path("/com/deepin/dde/daemon/Launcher")
            .property("Fullscreen")
            .set(true);
#else
    const QStringList args {
        "--print-reply",
        "--dest=com.deepin.dde.daemon.Launcher",
        "/com/deepin/dde/daemon/Launcher",
        "org.freedesktop.DBus.Properties.Set",
        "string:com.deepin.dde.daemon.Launcher",
        "string:Fullscreen",
        "variant:boolean:true"
    };
    QProcess::startDetached("dbus-send", args);
#endif
}

void WindowedFrame::onSwitchBtnClicked()
{
    // 常用 -> 所有分类是进入下一级，从具体分类或所有分类返回则是回到上一级
    const ViewTransition::Direction direction = m_displayMode == All ? ViewTransition::Forward
                                                                     : ViewTransition::Backward;

    m_appsView->stopScrolling();
    ViewTransition::run(m_appsView, direction, [this] {
        if (m_displayMode == All) {
            m_appsModel->setCategory(AppsListModel::Category);
            m_displayMode = Category;
        }
        else if (m_displayMode == Category && m_appsModel->category() != AppsListModel::Category) {
            m_appsModel->setCategory(AppsListModel::Category);
        }
        else {
            m_displayMode = All;
            m_appsModel->setCategory(AppsListModel::Custom);
        }

        m_switchBtn->updateStatus(m_displayMode);
        m_appsView->setModel(m_appsModel);
    });

    // each time press "switch btn" must hide tips label.
    hideTips();
    m_searchWidget->clear();
}

void WindowedFrame::onWMCompositeChanged()
{
    if (m_wmHelper->hasComposite()) {
        m_windowHandle.setWindowRadius(5);
        m_windowHandle.setBorderColor(QColor(255, 255, 255, .1 * 255));
    } else {
        m_windowHandle.setWindowRadius(0);
        m_windowHandle.setBorderColor(QColor("#2C3238"));
    }

    // the flyout gains or loses its shadow margin
    updateFlyoutStyle();
    if (visible()) {
        adjustPosition();
        applyFlyoutBlur();
    }
}

void WindowedFrame::updateFlyoutStyle()
{
    const bool wasFlyout = m_flyout;
    m_flyout = isDockV23Mode();
    m_flyoutShadow = QImage();

    const int margin = flyoutMargin();
    layout()->setContentsMargins(margin, margin, margin, margin);
    setFixedSize(m_leftWidget->width() + m_rightBar->width() + margin * 2,
                 FRAME_HEIGHT + margin * 2);
    update();

    if (DApplication::isWayland())
        return;

    if (m_flyout) {
        // the dxcb frame has no room for the shadow, nor a frame we want:
        // the shadow is painted in the window, around a WM blurred panel
        m_windowHandle.setShadowRadius(0);
        m_windowHandle.setWindowRadius(0);
        m_windowHandle.setEnableBlurWindow(false);
        m_windowHandle.setTranslucentBackground(true);
        m_windowHandle.setClipPath(QPainterPath());
    } else if (wasFlyout) {
        // back to the frame set up in the constructor
        DPlatformWindowHandle::setWindowBlurAreaByWM(this, QVector<DPlatformWindowHandle::WMBlurArea>());
        m_windowHandle.setShadowRadius(60);
        m_windowHandle.setWindowRadius(m_wmHelper->hasComposite() ? 5 : 0);
        m_windowHandle.setEnableBlurWindow(true);
        m_windowHandle.setTranslucentBackground(false);
    }
}

bool WindowedFrame::flyoutTranslucent() const
{
    return DApplication::isWayland() || m_wmHelper->hasComposite();
}

int WindowedFrame::flyoutMargin() const
{
    return m_flyout && flyoutTranslucent() ? kFlyoutShadowMargin : 0;
}

QRect WindowedFrame::flyoutPanelRect() const
{
    const int margin = flyoutMargin();
    return rect().marginsRemoved(QMargins(margin, margin, margin, margin));
}

void WindowedFrame::applyFlyoutBlur()
{
    const QRect panel = flyoutPanelRect();

    if (DApplication::isWayland()) {
        QWindow *win = windowHandle();
        if (!win)
            return;

        if (m_flyout) {
            // clicks on the shadow go to the windows below
            win->setMask(QRegion(panel));
            Wayland::LayerShellStyler::apply(win, kFlyoutRadius,
                Wayland::LayerShellStyler::roundedRegion(panel, kFlyoutRadius));
            return;
        }

        if (!win->mask().isEmpty())
            win->setMask(QRegion());
        Wayland::LayerShellStyler::apply(win, 5);
        return;
    }

    if (!m_flyout || !m_wmHelper->hasComposite())
        return;

    DPlatformWindowHandle::WMBlurArea area;
    area.x = panel.x();
    area.y = panel.y();
    area.width = panel.width();
    area.height = panel.height();
    area.xRadius = kFlyoutRadius;
    area.yRaduis = kFlyoutRadius;
    DPlatformWindowHandle::setWindowBlurAreaByWM(this, QVector<DPlatformWindowHandle::WMBlurArea>() << area);
}

void WindowedFrame::paintFlyout()
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

    const QRectF panel = flyoutPanelRect();

    if (!flyoutTranslucent()) {
        // X11 without a compositor shows no alpha: an opaque, square panel
        painter.fillRect(panel, QColor(36, 36, 36));
        painter.setPen(QPen(QColor(0, 0, 0, 255 * 0.5), 1));
        painter.drawRect(panel.adjusted(.5, .5, -.5, -.5));
        return;
    }

    QPainterPath path;
    path.addRoundedRect(panel, kFlyoutRadius, kFlyoutRadius);

    if (m_flyoutShadow.size() != size()) {
        QImage shadow(size(), QImage::Format_ARGB32_Premultiplied);
        shadow.fill(Qt::transparent);
        {
            QPainter shadowPainter(&shadow);
            shadowPainter.setRenderHint(QPainter::Antialiasing, true);
            shadowPainter.fillPath(path.translated(0, kFlyoutShadowOffset), Qt::black);
        }

        m_flyoutShadow = QImage(size(), QImage::Format_ARGB32_Premultiplied);
        m_flyoutShadow.fill(Qt::transparent);
        QPainter cachePainter(&m_flyoutShadow);
        qt_blurImage(&cachePainter, shadow, kFlyoutShadowBlur * 2.0, true, true);
    }

    QPainterPath outside;
    outside.addRect(rect());
    outside = outside.subtracted(path);
    painter.save();
    painter.setClipPath(outside);
    painter.setOpacity(0.5);
    painter.drawImage(0, 0, m_flyoutShadow);
    painter.restore();

    // the blend color of the dark dock flyouts over the compositor blur
    painter.fillPath(path, QColor(0, 0, 0, 64));

    painter.setPen(QPen(QColor(0, 0, 0, 255 * 0.5), 1));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(panel.adjusted(.5, .5, -.5, -.5), kFlyoutRadius - .5, kFlyoutRadius - .5);
}

void WindowedFrame::searchText(const QString &text)
{
    if (text.isEmpty()) {
        m_appsView->setModel(m_appsModel);
        hideTips();
    } else {
        if (m_appsView->model() != m_searchModel) {
            m_appsView->setModel(m_searchModel);
            m_searchModel->setDrawBackground(true);
            m_focusPos = Search;
        }

        m_appsManager->searchApp(text.trimmed());
    }

    m_displayMode = All;
}

void WindowedFrame::showTips(const QString &text)
{
    if (m_appsView->model() != m_searchModel)
        return;

    m_tipsLabel->setText(text);

    const QPoint center = m_appsView->rect().center() - m_tipsLabel->rect().center();
    m_tipsLabel->move(center);
    m_tipsLabel->setVisible(true);
    m_tipsLabel->raise();
}

void WindowedFrame::hideTips()
{
    m_tipsLabel->setVisible(false);
}

void WindowedFrame::prepareHideLauncher()
{
    if (!visible()) {
        return;
    }

    if (geometry().contains(QCursor::pos()) || m_menuWorker->menuGeometry().contains(QCursor::pos())) {
        return activateWindow(); /* get focus back */
    }

    hideLauncher();
}

void WindowedFrame::recoveryAll()
{
    // recovery list view
    m_displayMode = All;
    m_appsModel->setCategory(AppsListModel::Custom);
    m_appsView->setModel(m_appsModel);

    // recovery switch button
    m_switchBtn->show();
    m_switchBtn->updateStatus(All);
    hideTips();

    m_focusPos = LeftTop;
    m_rightBar->setCurrentCheck(false);
    m_switchBtn->setChecked(false);
}

void WindowedFrame::onOpacityChanged(const double value)
{
    setMaskAlpha(value * 255);
}
