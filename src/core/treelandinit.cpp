// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only
#include "treelandinit.h"
#include "common/treelandlogging.h"

#include <cstdio>

#include <DGuiApplicationHelper>
#include <QGuiApplication>
#include <QPalette>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <wrenderhelper.h>
#include <wlogging.h>
#include <wbackend.h>
#include <wserver.h>

#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#  include <private/qgenericunixtheme_p.h>
#else
#  include <private/qgenericunixthemes_p.h>
#endif

#include <qpa/qplatformtheme.h>

#include <wlr_all.h>

WAYLIB_SERVER_USE_NAMESPACE
DCORE_USE_NAMESPACE

namespace Treeland {

namespace {
class QDeepinTheme : public QGenericUnixTheme
{
public:
    const QPalette *palette(QPlatformTheme::Palette type) const override
    {
        if (type != QPlatformTheme::SystemPalette)
            return QGenericUnixTheme::palette(type);
        static QPalette palette;
        palette = Dtk::Gui::DGuiApplicationHelper::instance()->applicationPalette();
        return &palette;
    }
};

bool envValueIs(const char *name, const char *expected)
{
    return qgetenv(name).trimmed().compare(QByteArray(expected), Qt::CaseInsensitive) == 0;
}

void abortOnRendererConflict(const QByteArray &message)
{
    // DLog's console appender is not registered until after preInit(), and
    // Qt 6.12's fatal path aborts before a queued QDebug record reaches stderr.
    // Write the diagnostic synchronously first so the failure is always
    // visible in the journal/log even for this early startup error.
    fprintf(stderr, "%s\n", message.constData());
    fflush(stderr);
    qCCritical(lcTlCore).noquote() << message;
    qCFatal(lcTlCore).noquote() << message;
}

void validateRendererEnvironment()
{
    const QByteArray quickBackend = qgetenv("QT_QUICK_BACKEND").trimmed();
    const QByteArray wlrRenderer = qgetenv("WLR_RENDERER").trimmed();
    const QByteArray qsgRhiBackend = qgetenv("QSG_RHI_BACKEND").trimmed();
    const bool quickSoftware =
        quickBackend.compare("software", Qt::CaseInsensitive) == 0;

    if (quickSoftware) {
        if (wlrRenderer.compare("vulkan", Qt::CaseInsensitive) == 0
            || wlrRenderer.compare("gles2", Qt::CaseInsensitive) == 0) {
            abortOnRendererConflict(
                QByteArrayLiteral("Conflicting renderer configuration:"
                                  " QT_QUICK_BACKEND=software selects the Qt Quick software"
                                  " scene graph, which conflicts with WLR_RENDERER=")
                + wlrRenderer
                + QByteArrayLiteral(". Use WLR_RENDERER=pixman or leave both unset for"
                                    " auto-selection, or remove QT_QUICK_BACKEND=software"
                                    " to use a GPU scene graph."));
        }
        if (!qsgRhiBackend.isEmpty()) {
            abortOnRendererConflict(
                QByteArrayLiteral("Conflicting renderer configuration:"
                                  " QT_QUICK_BACKEND=software conflicts with QSG_RHI_BACKEND=")
                + qsgRhiBackend
                + QByteArrayLiteral(". Unset QSG_RHI_BACKEND or use a GPU scene graph."));
        }
    }

    if (envValueIs("WLR_RENDERER", "pixman") && !qsgRhiBackend.isEmpty()) {
        abortOnRendererConflict(
            QByteArrayLiteral("Conflicting renderer configuration: WLR_RENDERER=pixman"
                              " conflicts with QSG_RHI_BACKEND=")
            + qsgRhiBackend
            + QByteArrayLiteral(". Unset QSG_RHI_BACKEND or use WLR_RENDERER=gles2/vulkan."));
    }
}
}

std::unique_ptr<QGuiApplication> preInit(int &argc, char *argv[])
{
    WLog::init();
    validateRendererEnvironment();
    DTK_GUI_NAMESPACE::DGuiApplicationHelper::setAttribute(
        DTK_GUI_NAMESPACE::DGuiApplicationHelper::DontSaveApplicationTheme, true);
    WServer::initializeQPA({}, [](const QString &) {
        return static_cast<QPlatformTheme *>(new QDeepinTheme());
    });
    const bool softwareSceneGraph =
        envValueIs("QT_QUICK_BACKEND", "software") || envValueIs("WLR_RENDERER", "pixman");
    if (WRenderHelper::hasVulkanSupport() && envValueIs("WLR_RENDERER", "vulkan"))
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
    else if (!softwareSceneGraph)
        QGuiApplication::setAttribute(Qt::AA_UseOpenGLES);
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QGuiApplication::setQuitOnLastWindowClosed(false);
    QQuickStyle::setStyle("Chameleon");

    auto application = std::make_unique<QGuiApplication>(argc, argv);
    application->setOrganizationName("deepin");
    application->setApplicationName("treeland");
    return application;
}

void initTestServer(WServer *server)
{
    auto *backend = server->attach<WBackend>();
    auto *renderer = WRenderHelper::createRenderer(backend->handle());
    wlr_compositor_create(server->handle(), 6, renderer);
    wlr_subcompositor_create(server->handle());
}

void postInit()
{
    WRenderHelper::setupRendererBackend();
}

}
