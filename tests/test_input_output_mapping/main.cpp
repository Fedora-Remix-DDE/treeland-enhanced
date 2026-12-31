// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "core/rootsurfacecontainer.h"
#include "core/treeland.h"
#include "core/waylandserver.h"
#include "dconfig/dconfigmanager.h"
#include "output/output.h"
#include "output/outputmanager.h"
#include "seat/seatmanager.h"
#include "test-dconfig-service.h"
#include "test-environment.h"

#include <wcursor.h>
#include <winputdevice.h>
#include <woutput.h>
#include <woutputlayout.h>
#include <woutputrenderwindow.h>
#include <wseat.h>
#include <wlr_all.h>
extern "C" {
#include <wlr/interfaces/wlr_touch.h>
}

#include <QGuiApplication>
#include <QPointer>
#include <QRectF>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

// A synthetic touch device assigned through the production SeatManager path.
// The backend owns the native device in production; this fixture owns it and
// detaches it before finishing the wlroots wrapper.
class TestTouchDevice
{
public:
    TestTouchDevice(const char *name,
                    const QString &outputName,
                    WaylandServer *server,
                    WSeat *seat)
    {
        wlr_touch_init(&touch, nullptr, name);
        if (!outputName.isEmpty())
            touch.output_name = strdup(outputName.toUtf8().constData());
        device = new WInputDevice(&touch.base, true);
        server->seatManager()->assignDevice(device,
                                            server->window(),
                                            server->rootSurfaceContainer()->outputLayout(),
                                            seat);
    }

    ~TestTouchDevice()
    {
        delete device;
        wlr_touch_finish(&touch);
    }

    wlr_touch touch {};
    WInputDevice *device = nullptr;
};

class TestPointerDevice
{
public:
    TestPointerDevice(const char *name,
                      const QString &outputName,
                      WaylandServer *server,
                      WSeat *seat)
    {
        wlr_pointer_init(&pointer, nullptr, name);
        if (!outputName.isEmpty())
            pointer.output_name = strdup(outputName.toUtf8().constData());
        device = new WInputDevice(&pointer.base, true);
        server->seatManager()->assignDevice(device,
                                            server->window(),
                                            server->rootSurfaceContainer()->outputLayout(),
                                            seat);
    }

    ~TestPointerDevice()
    {
        delete device;
        wlr_pointer_finish(&pointer);
    }

    wlr_pointer pointer {};
    WInputDevice *device = nullptr;
};

void sendTouchDown(wlr_touch *touch, double x, double y, int32_t id, uint32_t time)
{
    wlr_touch_down_event event {};
    event.touch = touch;
    event.time_msec = time;
    event.touch_id = id;
    event.x = x;
    event.y = y;
    wl_signal_emit_mutable(&touch->events.down, &event);
}

void sendTouchUp(wlr_touch *touch, int32_t id, uint32_t time)
{
    wlr_touch_up_event event {};
    event.touch = touch;
    event.time_msec = time;
    event.touch_id = id;
    wl_signal_emit_mutable(&touch->events.up, &event);
    wl_signal_emit_mutable(&touch->events.frame, nullptr);
}

void sendPointerAbsolute(wlr_pointer *pointer, double x, double y, uint32_t time)
{
    wlr_pointer_motion_absolute_event event {};
    event.pointer = pointer;
    event.time_msec = time;
    event.x = x;
    event.y = y;
    wl_signal_emit_mutable(&pointer->events.motion_absolute, &event);
    wl_signal_emit_mutable(&pointer->events.frame, pointer);
}

void sendPointerRelative(wlr_pointer *pointer, double dx, double dy, uint32_t time)
{
    wlr_pointer_motion_event event {};
    event.pointer = pointer;
    event.time_msec = time;
    event.delta_x = dx;
    event.delta_y = dy;
    event.unaccel_dx = dx;
    event.unaccel_dy = dy;
    wl_signal_emit_mutable(&pointer->events.motion, &event);
    wl_signal_emit_mutable(&pointer->events.frame, pointer);
}

QRectF layoutBox(WOutputLayout *layout, WOutput *output)
{
    wlr_box box {};
    wlr_output_layout_get_box(layout->handle(), output->handle(), &box);
    return QRectF(box.x, box.y, box.width, box.height);
}

// Mirrors wlroots' normalized absolute-to-output transform followed by the
// cursor layout box mapping. The layout box dimensions already include the
// output transform and scale.
QPointF expectedAbsolutePoint(const QRectF &box, WOutput::Transform transform, double x, double y)
{
    double nx = x;
    double ny = y;
    switch (transform) {
    case WOutput::Transform::R90:
        nx = 1.0 - y;
        ny = x;
        break;
    case WOutput::Transform::R180:
        nx = 1.0 - x;
        ny = 1.0 - y;
        break;
    case WOutput::Transform::R270:
        nx = y;
        ny = 1.0 - x;
        break;
    case WOutput::Transform::Normal:
    default:
        break;
    }
    return QPointF(box.x() + box.width() * nx, box.y() + box.height() * ny);
}

bool commitOutputTransform(Output *output, WOutput::Transform transform)
{
    if (!output || !output->output())
        return false;
    wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_transform(&state, static_cast<wl_output_transform>(transform));
    const bool ok = wlr_output_commit_state(output->output()->handle(), &state);
    wlr_output_state_finish(&state);
    if (!ok || output->output()->orientation() != transform)
        return false;
    output->applyPendingGeometry();
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    return true;
}

bool pointsNear(const QPointF &actual, const QPointF &expected, qreal tolerance = 1.0)
{
    return qAbs(actual.x() - expected.x()) <= tolerance
        && qAbs(actual.y() - expected.y()) <= tolerance;
}

} // namespace

class InputOutputMappingTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        auto *server = WaylandServer::instance();
        QVERIFY(server);
        auto *outputManager = server->outputHardware();
        auto *root = server->rootSurfaceContainer();
        auto *layout = root ? root->outputLayout() : nullptr;
        QVERIFY(outputManager && root && layout);

        QTRY_VERIFY_WITH_TIMEOUT(outputManager->initialOutputScanFinished()
                                     && root->outputs().size() == 2,
                                 20s);
        QTRY_VERIFY_WITH_TIMEOUT(root->primaryOutput() && root->primaryOutput()->output(), 10s);
        QTRY_COMPARE_WITH_TIMEOUT(layout->outputs().size(), 2, 10s);

        m_output1 = outputByName(QStringLiteral("HEADLESS-1"));
        m_output2 = outputByName(QStringLiteral("HEADLESS-2"));
        QVERIFY(m_output1 && m_output2);
        QVERIFY(m_output1->output() && m_output2->output());

        // The mapping assertions use the actual layout boxes. Pin the two
        // heads so a transform on one does not auto-place the other head.
        layout->move(m_output1->output(), QPoint(0, 0));
        layout->move(m_output2->output(), QPoint(1920, 0));
        QTRY_VERIFY_WITH_TIMEOUT(!m_output1->geometry().isEmpty()
                                     && !m_output2->geometry().isEmpty(),
                                 10s);
        m_initialPrimary = root->primaryOutput();
    }

    void init()
    {
        auto *server = WaylandServer::instance();
        auto *root = server->rootSurfaceContainer();

        for (Output *output : {m_output1.data(), m_output2.data()}) {
            if (output && output->output()) {
                QVERIFY(commitOutputTransform(output, WOutput::Transform::Normal));
            }
        }
        if (m_initialPrimary)
            root->setPrimaryOutput(m_initialPrimary);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    }

    void cleanup()
    {
        // Tests own and destroy their synthetic devices. Do not touch the
        // startup outputs here: outputRemovalClearsMapping destroys one near
        // the end of this process.
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    }

    void touchInputFollowsOutputRotation()
    {
        auto *server = WaylandServer::instance();
        auto *root = server->rootSurfaceContainer();
        auto *layout = root->outputLayout();
        Output *primary = root->primaryOutput();
        QVERIFY(primary && primary->output());

        TestTouchDevice touch("test-touch-rotation", QString(), server, server->seat());
        QVERIFY(touch.device->output() == primary->output());

        for (const auto transform : {WOutput::Transform::Normal,
                                     WOutput::Transform::R90,
                                     WOutput::Transform::R180,
                                     WOutput::Transform::R270}) {
            QVERIFY(commitOutputTransform(primary, transform));
            const QRectF box = layoutBox(layout, primary->output());
            QVERIFY(box.width() > 0 && box.height() > 0);

            constexpr double x = 0.25;
            constexpr double y = 0.6;
            sendTouchDown(&touch.touch, x, y, 1, 100);
            const QPointF expected = expectedAbsolutePoint(box, transform, x, y);
            const QPointF actual = root->cursor()->position();
            QVERIFY2(pointsNear(actual, expected),
                     qPrintable(QStringLiteral("transform %1: actual (%2,%3) expected (%4,%5)")
                                    .arg(static_cast<int>(transform))
                                    .arg(actual.x())
                                    .arg(actual.y())
                                    .arg(expected.x())
                                    .arg(expected.y())));
            sendTouchUp(&touch.touch, 1, 110);
        }
    }

    void nestedPointerFollowsBackendOutput()
    {
        auto *server = WaylandServer::instance();
        auto *root = server->rootSurfaceContainer();
        auto *layout = root->outputLayout();
        QVERIFY(m_output1 && m_output2);

        Output *primary = root->primaryOutput();
        Output *other = primary == m_output1.data() ? m_output2.data() : m_output1.data();
        QVERIFY(other && other->output());

        TestPointerDevice pointer("test-nested-pointer",
                                  other->output()->name(),
                                  server,
                                  server->seat());
        QCOMPARE(pointer.device->outputName(), other->output()->name());
        QVERIFY(pointer.device->output() == other->output());

        QVERIFY(commitOutputTransform(other, WOutput::Transform::R90));
        const QRectF box = layoutBox(layout, other->output());
        QVERIFY(box.width() > 0 && box.height() > 0);

        constexpr double x = 0.3;
        constexpr double y = 0.7;
        sendPointerAbsolute(&pointer.pointer, x, y, 200);
        const QPointF expected = expectedAbsolutePoint(box, WOutput::Transform::R90, x, y);
        const QPointF actual = root->cursor()->position();
        QVERIFY2(pointsNear(actual, expected),
                 qPrintable(QStringLiteral("actual (%1,%2) expected (%3,%4)")
                                .arg(actual.x())
                                .arg(actual.y())
                                .arg(expected.x())
                                .arg(expected.y())));
    }

    void touchFallbackFollowsPrimaryOutput()
    {
        auto *server = WaylandServer::instance();
        auto *root = server->rootSurfaceContainer();
        auto *layout = root->outputLayout();
        Output *primary = root->primaryOutput();
        QVERIFY(primary && primary->output());

        TestTouchDevice touch("test-touch-primary", QString(), server, server->seat());
        QVERIFY(touch.device->output() == primary->output());

        Output *other = primary == m_output1.data() ? m_output2.data() : m_output1.data();
        QVERIFY(other && other->output());
        root->setPrimaryOutput(other);
        QTRY_VERIFY_WITH_TIMEOUT(touch.device->output() == other->output(), 5s);

        QVERIFY(commitOutputTransform(other, WOutput::Transform::R180));
        const QRectF box = layoutBox(layout, other->output());
        constexpr double x = 0.2;
        constexpr double y = 0.8;
        sendTouchDown(&touch.touch, x, y, 2, 300);
        const QPointF expected = expectedAbsolutePoint(box, WOutput::Transform::R180, x, y);
        const QPointF actual = root->cursor()->position();
        QVERIFY2(pointsNear(actual, expected),
                 qPrintable(QStringLiteral("actual (%1,%2) expected (%3,%4)")
                                .arg(actual.x())
                                .arg(actual.y())
                                .arg(expected.x())
                                .arg(expected.y())));
        sendTouchUp(&touch.touch, 2, 310);

        root->setPrimaryOutput(m_initialPrimary);
        QTRY_VERIFY_WITH_TIMEOUT(touch.device->output() == m_initialPrimary->output(), 5s);
    }

    void touchMappingSurvivesReattach()
    {
        auto *server = WaylandServer::instance();
        auto *root = server->rootSurfaceContainer();
        auto *layout = root->outputLayout();
        Output *primary = root->primaryOutput();
        QVERIFY(primary && primary->output());

        TestTouchDevice touch("test-touch-reattach", QString(), server, server->seat());
        QVERIFY(touch.device->output() == primary->output());

        server->seat()->detachInputDevice(touch.device);
        QVERIFY(touch.device->output() == primary->output());
        server->seatManager()->assignDeviceToSeat(touch.device, server->seat()->name());
        QVERIFY(touch.device->output() == primary->output());

        QVERIFY(commitOutputTransform(primary, WOutput::Transform::R270));
        const QRectF box = layoutBox(layout, primary->output());
        constexpr double x = 0.4;
        constexpr double y = 0.65;
        sendTouchDown(&touch.touch, x, y, 3, 400);
        const QPointF expected = expectedAbsolutePoint(box, WOutput::Transform::R270, x, y);
        const QPointF actual = root->cursor()->position();
        QVERIFY2(pointsNear(actual, expected),
                 qPrintable(QStringLiteral("actual (%1,%2) expected (%3,%4)")
                                .arg(actual.x())
                                .arg(actual.y())
                                .arg(expected.x())
                                .arg(expected.y())));
        sendTouchUp(&touch.touch, 3, 410);
    }

    void relativePointerStaysInLayoutCoordinates()
    {
        auto *server = WaylandServer::instance();
        auto *root = server->rootSurfaceContainer();
        auto *layout = root->outputLayout();
        Output *primary = root->primaryOutput();
        QVERIFY(primary && primary->output());

        TestPointerDevice pointer("test-relative-pointer", QString(), server, server->seat());
        QVERIFY(pointer.device->output() == nullptr);

        QVERIFY(commitOutputTransform(primary, WOutput::Transform::R90));
        const QRectF box = layoutBox(layout, primary->output());
        const QPointF start = box.center();
        server->setCursorPosition(start);
        QVERIFY(pointsNear(root->cursor()->position(), start));

        sendPointerRelative(&pointer.pointer, 12.0, -7.0, 500);
        const QPointF after = root->cursor()->position();
        QVERIFY2(pointsNear(after, start + QPointF(12.0, -7.0)),
                 qPrintable(QStringLiteral("after (%1,%2) start (%3,%4)")
                                .arg(after.x())
                                .arg(after.y())
                                .arg(start.x())
                                .arg(start.y())));
    }

    void outputRemovalRemapsTouchDevice()
    {
        auto *server = WaylandServer::instance();
        auto *root = server->rootSurfaceContainer();
        auto *layout = root->outputLayout();
        QVERIFY(m_output1 && m_output2 && m_output1->output() && m_output2->output());

        root->setPrimaryOutput(m_output1);
        TestTouchDevice touch("test-touch-removal", QString(), server, server->seat());
        QVERIFY(touch.device->output() == m_output1->output());

        wlr_output *removedHandle = m_output1->output()->handle();
        m_output1 = nullptr;
        wlr_output_destroy(removedHandle);

        QTRY_VERIFY_WITH_TIMEOUT(root->outputs().size() == 1, 10s);
        QTRY_VERIFY_WITH_TIMEOUT(root->primaryOutput() == m_output2, 10s);
        QTRY_VERIFY_WITH_TIMEOUT(touch.device->output() == m_output2->output(), 10s);
        QVERIFY(layout->outputs().contains(m_output2->output()));

        QVERIFY(commitOutputTransform(m_output2, WOutput::Transform::R90));
        const QRectF box = layoutBox(layout, m_output2->output());
        constexpr double x = 0.35;
        constexpr double y = 0.55;
        sendTouchDown(&touch.touch, x, y, 4, 600);
        const QPointF expected = expectedAbsolutePoint(box, WOutput::Transform::R90, x, y);
        const QPointF actual = root->cursor()->position();
        QVERIFY2(pointsNear(actual, expected),
                 qPrintable(QStringLiteral("actual (%1,%2) expected (%3,%4)")
                                .arg(actual.x())
                                .arg(actual.y())
                                .arg(expected.x())
                                .arg(expected.y())));
        sendTouchUp(&touch.touch, 4, 610);
    }

private:
    static Output *outputByName(const QString &name)
    {
        auto *server = WaylandServer::instance();
        auto *root = server ? server->rootSurfaceContainer() : nullptr;
        if (!root)
            return nullptr;
        for (Output *output : root->outputs()) {
            if (output && output->output() && output->output()->name() == name)
                return output;
        }
        return nullptr;
    }

    QPointer<Output> m_output1;
    QPointer<Output> m_output2;
    QPointer<Output> m_initialPrimary;
};

int main(int argc, char *argv[])
{
    qputenv("QML_DISABLE_DISK_CACHE", "1");
    qputenv("TREELAND_DISABLE_WALLPAPER", "1");
    TestEnvironment::quietLogging();

    TestDConfigService dconfigService;
    auto *application = TestEnvironment::startServices(argc, argv, dconfigService);
    if (!application)
        return 1;
    if (!TestEnvironment::registerServices()) {
        dconfigService.stop();
        return 1;
    }

    DConfigManager dConfigManager(application);
    Treeland::Treeland treeland;

    if (!TestEnvironment::waitForWaylandServer()) {
        dconfigService.stop();
        return 1;
    }

    InputOutputMappingTest test;
    const int result = QTest::qExec(&test, argc, argv);
    dconfigService.stop();
    TestEnvironment::exitProcess(result);
}

#include "main.moc"
