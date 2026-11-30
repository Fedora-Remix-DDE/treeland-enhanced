// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include <wbackend.h>
#include <wbufferrenderer.h>
#include <wquicktextureproxy.h>
#include <woutput.h>
#include <woutputlayer.h>
#include <woutputrenderwindow.h>
#include <woutputviewport.h>
#include <wrenderhelper.h>
#include <wsgtextureprovider.h>
#include <wserver.h>
#include <wlr_all.h>
#include <wsurface.h>

extern "C" {
#include <wlr/interfaces/wlr_output.h>
}

#include <QGuiApplication>
#include <QPainter>
#include <QQuickPaintedItem>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSGImageNode>
#include <QSGRendererInterface>
#include <QTest>

#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-protocol.h>

WAYLIB_SERVER_USE_NAMESPACE

namespace {
struct CursorCallCounter {
    bool (*setCursor)(wlr_output *, wlr_buffer *, int, int) = nullptr;
    bool (*moveCursor)(wlr_output *, int, int) = nullptr;
    int setCalls = 0;
    int moveCalls = 0;
};

CursorCallCounter *g_cursorCallCounter = nullptr;

bool countingSetCursor(wlr_output *output, wlr_buffer *buffer, int hotspotX, int hotspotY)
{
    Q_ASSERT(g_cursorCallCounter && g_cursorCallCounter->setCursor);
    ++g_cursorCallCounter->setCalls;
    return g_cursorCallCounter->setCursor(output, buffer, hotspotX, hotspotY);
}

bool countingMoveCursor(wlr_output *output, int x, int y)
{
    Q_ASSERT(g_cursorCallCounter && g_cursorCallCounter->moveCursor);
    ++g_cursorCallCounter->moveCalls;
    return g_cursorCallCounter->moveCursor(output, x, y);
}

const struct wl_surface_interface noopSurfaceImplementation = {};

void frameCallbackDestroyed(wl_resource *resource)
{
    auto *destroyed = static_cast<bool *>(wl_resource_get_user_data(resource));
    if (destroyed)
        *destroyed = true;
}

void initTestSurface(wlr_surface *surface, wl_resource *resource)
{
    *surface = {};
    surface->resource = resource;
    wl_signal_init(&surface->events.client_commit);
    wl_signal_init(&surface->events.commit);
    wl_signal_init(&surface->events.map);
    wl_signal_init(&surface->events.unmap);
    wl_signal_init(&surface->events.new_subsurface);
    wl_signal_init(&surface->events.destroy);
    wl_list_init(&surface->current.frame_callback_list);
    wl_list_init(&surface->current.subsurfaces_below);
    wl_list_init(&surface->current.subsurfaces_above);
    wl_list_init(&surface->current_outputs);
    wl_list_init(&surface->current.cached_state_link);
    wl_list_init(&surface->pending.frame_callback_list);
    wl_list_init(&surface->pending.subsurfaces_below);
    wl_list_init(&surface->pending.subsurfaces_above);
    wl_list_init(&surface->pending.cached_state_link);
    wlr_addon_set_init(&surface->addons);
}
}

class CursorImage : public QQuickPaintedItem
{
public:
    using QQuickPaintedItem::QQuickPaintedItem;

    void paint(QPainter *painter) override
    {
        painter->fillRect(boundingRect(), Qt::red);
    }
};

class ProviderImageItem : public QQuickItem
{
public:
    explicit ProviderImageItem(WSGTextureProvider *provider, QQuickItem *parent = nullptr)
        : QQuickItem(parent)
        , m_provider(provider)
    {
        setFlag(QQuickItem::ItemHasContents, true);
    }

    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override
    {
        QSGTexture *texture = m_provider->texture();
        if (!texture) {
            delete oldNode;
            return nullptr;
        }
        auto *node = static_cast<QSGImageNode *>(oldNode);
        if (!node) {
            node = window()->createImageNode();
            node->setOwnsTexture(false);
        }
        node->setTexture(texture);
        node->setRect(QRectF(QPointF(0, 0), size()));
        node->setSourceRect(QRectF(QPointF(0, 0),
                                   QSizeF(texture->textureSize())));
        node->setFiltering(QSGTexture::Nearest);
        return node;
    }

private:
    WSGTextureProvider *m_provider = nullptr;
};

class OutputFrameTest : public QObject
{
    Q_OBJECT

    void checkCursorPixels(wlr_buffer *buffer)
    {
        void *data = nullptr;
        uint32_t format = 0;
        size_t stride = 0;
        QVERIFY(wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ,
                                                 &data, &format, &stride));
        const auto end = qScopeGuard([&] { wlr_buffer_end_data_ptr_access(buffer); });
        QImage image(static_cast<uchar *>(data), buffer->width, buffer->height, stride,
                     QImage::Format_ARGB32_Premultiplied);
        QCOMPARE(image.pixelColor(8, 8), QColor(Qt::red));
        if (buffer->height > 16)
            QCOMPARE(image.pixelColor(8, 16), QColor(Qt::transparent));
    }

    QColor mirrorPixel(WOutputViewport &mirror, int x)
    {
        auto *buffer = mirror.bufferRenderer()->lastBuffer();
        void *data = nullptr;
        uint32_t format = 0;
        size_t stride = 0;
        if (!buffer || !wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ,
                                                         &data, &format, &stride))
            return {};
        const auto end = qScopeGuard([&] { wlr_buffer_end_data_ptr_access(buffer); });
        return QImage(static_cast<const uchar *>(data), buffer->width, buffer->height,
                      stride, QImage::Format_RGB32).pixelColor(x, 18);
    }

    void mirrorCursor(WOutputRenderWindow &window, WOutputViewport &source, WOutputViewport &mirror)
    {
        source.setColorLoadPolicy(WGlobal::ColorLoadPolicy::Clear);
        source.bufferRenderer()->setClearColor(Qt::black);
        QQuickItem content(window.contentItem());
        content.setX(64);
        content.setSize({64, 64});
        WQuickTextureProxy proxy(&content);
        proxy.setSize(content.size());
        proxy.setSourceItem(&source);
        mirror.setX(64);
        mirror.setInput(&content);
        mirror.setDepends({&source});

        CursorImage image(window.contentItem());
        image.setSize({16, 16});
        image.setPosition({8, 10});
        WOutputLayer layer(&image);
        layer.setFlags(WOutputLayer::Cursor);
        layer.setOutputs({&source});
        layer.setKeepLayer(true);
        source.output()->setForceSoftwareCursor(true);
        const auto cleanup = qScopeGuard([&] {
            layer.setEnabled(false);
            source.output()->setForceSoftwareCursor(false);
            mirror.resetInput();
            mirror.setDepends({});
        });
        auto render = [&] {
            source.output()->handle()->frame_pending = false;
            window.render(&source, true);
            mirror.output()->handle()->frame_pending = false;
            window.render(&mirror, true);
        };
        // Inline software cursor before the independent cursor layer is enabled.
        render();
        render();
        QCOMPARE(mirrorPixel(mirror, 16), QColor(Qt::red));
        image.setVisible(false);
        render();
        QVERIFY(mirrorPixel(mirror, 16) != QColor(Qt::red));
        layer.setEnabled(true);
        image.setVisible(true);
        render();
        QVERIFY(source.output()->handle()->cursor_front_buffer);
        checkCursorPixels(source.output()->handle()->cursor_front_buffer);
        QCOMPARE(mirrorPixel(mirror, 16), QColor(Qt::red));
        image.setX(32);
        source.output()->handle()->frame_pending = false;
        wlr_output_send_frame(source.output()->handle());
        mirror.output()->handle()->frame_pending = false;
        wlr_output_send_frame(mirror.output()->handle());
        QVERIFY(mirrorPixel(mirror, 16) != QColor(Qt::red));
        QCOMPARE(mirrorPixel(mirror, 40), QColor(Qt::red));

        // Hardware planes are mapped separately and must leave the texture.
        source.output()->setForceSoftwareCursor(false);
        render();
        QVERIFY(source.output()->handle()->hardware_cursor);
        QVERIFY(mirrorPixel(mirror, 40) != QColor(Qt::red));
        source.output()->setForceSoftwareCursor(true);
        render();
        QCOMPARE(mirrorPixel(mirror, 40), QColor(Qt::red));
        image.setVisible(false);
        render();
        QVERIFY(mirrorPixel(mirror, 40) != QColor(Qt::red));
    }

    void cursorCapture(WOutputRenderWindow &window, WOutputViewport &viewport)
    {
        auto *output = viewport.output();
        auto *out = output->handle();

        CursorImage image(window.contentItem());
        image.setSize({16, 16});
        image.setPosition({8, 10});
        WOutputLayer layer(&image);
        output->setForceSoftwareCursor(true);
        QVERIFY(output->forceSoftwareCursor());
        layer.setFlags(WOutputLayer::Cursor);
        layer.setCursorHotSpot({2, 3});
        layer.setOutputs({&viewport});
        layer.setKeepLayer(true);
        layer.setEnabled(true);
        const auto detach = qScopeGuard([&] { layer.setEnabled(false); });
        auto frame = [&] {
            viewport.update();
            out->frame_pending = false;
            wlr_output_send_frame(out);
        };

        // Capture starts in software mode, before any plane has been used.
        frame();
        QVERIFY(!out->hardware_cursor);
        QVERIFY(out->cursor_swapchain && out->cursor_front_buffer);
        wlr_ext_image_capture_source_v1 source;
        wlr_ext_image_capture_source_v1_init(&source, nullptr);
        const auto finish = qScopeGuard([&] { wlr_ext_image_capture_source_v1_finish(&source); });
        QVERIFY(wlr_ext_image_capture_source_v1_set_constraints_from_swapchain(
            &source, out->cursor_swapchain, out->renderer));
        QCOMPARE(source.width, 16u);
        QCOMPARE(source.height, 16u);
        QVERIFY(source.shm_formats_len > 0);
        checkCursorPixels(out->cursor_front_buffer);

        output->setForceSoftwareCursor(false);
        frame();
        QVERIFY(out->hardware_cursor && out->hardware_cursor->visible);
        QCOMPARE(out->hardware_cursor->hotspot_x, 2);
        QCOMPARE(out->hardware_cursor->hotspot_y, 3);
        QCOMPARE(out->hardware_cursor->x, 10.);
        QCOMPARE(out->hardware_cursor->y, 13.);
        output->setForceSoftwareCursor(true);
        frame();
        QVERIFY(!out->hardware_cursor && out->cursor_front_buffer);
        checkCursorPixels(out->cursor_front_buffer);
        wlr_output_lock_software_cursors(out, true);
        output->setForceSoftwareCursor(false);
        frame();
        QVERIFY(!out->hardware_cursor && out->cursor_front_buffer);
        QCOMPARE(out->cursor_swapchain->width, 16);
        QCOMPARE(out->cursor_swapchain->height, 16);
        checkCursorPixels(out->cursor_front_buffer);
        wlr_output_lock_software_cursors(out, false);
        frame();
        QVERIFY(out->hardware_cursor);
        layer.setEnabled(false);
        QVERIFY(!out->hardware_cursor && !out->cursor_front_buffer);

        // Headless commits require the original backend vtable. Simulate a
        // fixed-size plane without calling that backend's commit hook.
        auto *original = out->impl;
        auto impl = *original;
        impl.commit = [](wlr_output *, const wlr_output_state *) { return true; };
        impl.get_cursor_sizes = [](wlr_output *, size_t *count) {
            static const wlr_output_cursor_size sizes[] = {{16, 32}};
            *count = 1;
            return sizes;
        };
        out->impl = &impl;
        const auto restore = qScopeGuard([&] { out->impl = original; });
        layer.setEnabled(true);
        frame();
        QVERIFY(out->hardware_cursor && out->cursor_front_buffer);
        QCOMPARE(out->cursor_swapchain->width, 16);
        QCOMPARE(out->cursor_swapchain->height, 32);
        QCOMPARE(out->cursor_front_buffer->height, 32);
        checkCursorPixels(out->cursor_front_buffer);

        impl.set_cursor = [](wlr_output *, wlr_buffer *buffer, int, int) { return !buffer; };
        frame();
        QVERIFY(!out->hardware_cursor && out->cursor_front_buffer);
        checkCursorPixels(out->cursor_front_buffer);

        impl.get_cursor_sizes = [](wlr_output *, size_t *count) -> const wlr_output_cursor_size * {
            *count = 0;
            return nullptr;
        };
        impl.get_cursor_formats = [](wlr_output *, uint32_t) -> const wlr_drm_format_set * {
            return nullptr;
        };
        image.update();
        frame();
        QVERIFY(!out->hardware_cursor && out->cursor_front_buffer);
        QCOMPARE(out->cursor_swapchain->height, 16);
        QCOMPARE(out->cursor_front_buffer->height, 16);
        layer.setEnabled(false);
    }

    void vulkanCursorSteadyState(WOutputRenderWindow &window, WOutputViewport &viewport)
    {
        // GLES2 behavior is intentionally left untouched by the Vulkan cursor
        // fast path; exercise the call-count assertions on the Vulkan renderer.
        if (!wlr_renderer_is_vk(window.renderer()))
            return;

        auto *output = viewport.output();
        auto *out = output->handle();
        CursorImage image(window.contentItem());
        image.setSize({16, 16});
        image.setPosition({8, 10});
        WOutputLayer layer(&image);
        layer.setFlags(WOutputLayer::Cursor);
        layer.setCursorHotSpot({2, 3});
        layer.setOutputs({&viewport});
        layer.setKeepLayer(true);
        layer.setEnabled(true);
        const auto cleanup = qScopeGuard([&] { layer.setEnabled(false); });
        auto frame = [&] {
            viewport.update();
            out->frame_pending = false;
            wlr_output_send_frame(out);
        };

        frame();
        QVERIFY(out->hardware_cursor && out->cursor_front_buffer);

        auto *original = out->impl;
        auto impl = *original;
        CursorCallCounter counter;
        counter.setCursor = impl.set_cursor;
        counter.moveCursor = impl.move_cursor;
        impl.commit = [](wlr_output *, const wlr_output_state *) { return true; };
        impl.set_cursor = countingSetCursor;
        impl.move_cursor = countingMoveCursor;
        out->impl = &impl;
        g_cursorCallCounter = &counter;
        const auto restore = qScopeGuard([&] {
            out->impl = original;
            g_cursorCallCounter = nullptr;
        });

        for (int i = 0; i < 4; ++i)
            frame();
        QCOMPARE(counter.setCalls, 0);
        QCOMPARE(counter.moveCalls, 0);

        image.update();
        frame();
        QCOMPARE(counter.setCalls, 1);
        QCOMPARE(counter.moveCalls, 1);
        counter.setCalls = 0;
        counter.moveCalls = 0;
        for (int i = 0; i < 3; ++i)
            frame();
        QCOMPARE(counter.setCalls, 0);
        QCOMPARE(counter.moveCalls, 0);

        // Moving the hardware cursor only updates its plane position; it must
        // not upload the cursor buffer or re-arm set_cursor.
        image.setPosition({20, 22});
        frame();
        QCOMPARE(counter.setCalls, 0);
        QCOMPARE(counter.moveCalls, 1);
        QCOMPARE(out->hardware_cursor->x, 22.);
        QCOMPARE(out->hardware_cursor->y, 25.);
    }

    void surfaceFrameDoneTiming(WOutputRenderWindow &window, WServer &server,
                                WOutput *output, WOutputViewport &viewport)
    {
        int fds[2];
        QVERIFY(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
        wl_client *client = wl_client_create(server.handle(), fds[0]);
        QVERIFY(client);
        wl_resource *surfaceResource = wl_resource_create(
            client, &wl_surface_interface, 1, 1);
        QVERIFY(surfaceResource);
        wl_resource_set_implementation(surfaceResource, &noopSurfaceImplementation,
                                       nullptr, nullptr);

        bool callbackDestroyed = false;
        wl_resource *callbackResource = wl_resource_create(
            client, &wl_callback_interface, 1, 2);
        QVERIFY(callbackResource);
        wl_resource_set_implementation(callbackResource, nullptr, &callbackDestroyed,
                                       frameCallbackDestroyed);

        wlr_surface nativeSurface;
        initTestSurface(&nativeSurface, surfaceResource);
        wl_list_insert(&nativeSurface.current.frame_callback_list,
                       wl_resource_get_link(callbackResource));

        auto *surface = new WSurface(&nativeSurface);
        const auto cleanup = qScopeGuard([&] {
            delete surface;
            if (!callbackDestroyed)
                wl_resource_destroy(callbackResource);
            wl_resource_destroy(surfaceResource);
            wlr_addon_set_finish(&nativeSurface.addons);
            wl_client_destroy(client);
            close(fds[1]);
        });

        surface->enterOutput(output);
        QCOMPARE(surface->framePacingOutput(), output);

        auto *out = output->handle();
        const bool deferred = window.rendererInterface()
            && window.rendererInterface()->graphicsApi() == QSGRendererInterface::Vulkan
            && WRenderHelper::isVulkanRenderer(window.renderer());

        // Prime the render window, then complete the priming flip before
        // setting up the frame whose callback ordering is under test.
        auto renderFrame = [&] {
            viewport.update();
            out->frame_pending = false;
            window.render(&viewport, true);
        };
        renderFrame();
        if (out->frame_pending)
            wlr_output_send_frame(out);

        renderFrame();
        QVERIFY(out->frame_pending);

        window.notifySurfaceFrameDone(surface);
        if (deferred)
            QVERIFY(!callbackDestroyed);
        else
            QVERIFY(callbackDestroyed);

        // Completing the page flip must deliver the deferred callback.
        wlr_output_send_frame(out);
        QVERIFY(callbackDestroyed);
    }

    void vulkanTextureWrapperRecycling(WOutputRenderWindow &window,
                                       wlr_allocator *allocator,
                                       WOutputViewport &viewport)
    {
        if (!window.rhi() || !window.rendererInterface()
            || window.rendererInterface()->graphicsApi()
                != QSGRendererInterface::Vulkan) {
            return;
        }

        const auto *formats = WRenderHelper::renderFormats(window.renderer());
        QVERIFY(formats && formats->len > 0);
        auto *out = viewport.output()->handle();
        auto frame = [&] {
            viewport.update();
            out->frame_pending = false;
            wlr_output_send_frame(out);
        };

        WSGTextureProvider provider(&window);
        ProviderImageItem item(&provider, window.contentItem());
        item.setSize({32, 32});
        item.setVisible(true);
        auto setBuffer = [&](int width, int height) {
            wlr_buffer *buffer = wlr_allocator_create_buffer(
                allocator, width, height, &formats->formats[0]);
            QVERIFY(buffer);
            provider.setBuffer(buffer);
            // The provider holds its own lock; drop the allocator reference.
            wlr_buffer_drop(buffer);
            item.update();
        };

        QSGTexture *texture = nullptr;
        QRhiTexture *wrapper = nullptr;
        for (int i = 0; i < 4; ++i) {
            setBuffer(32, 32);
            QVERIFY(provider.hasTexture());
            QVERIFY(provider.texture());
            if (!texture) {
                texture = provider.texture();
                wrapper = texture->rhiTexture();
                QVERIFY(wrapper);
            } else {
                QCOMPARE(provider.texture(), texture);
                QCOMPARE(provider.texture()->rhiTexture(), wrapper);
            }
            frame();
        }

        // A size change cannot reuse the carrier QRhiTexture; it must publish
        // a new wrapper and retire the old image view safely.
        setBuffer(64, 64);
        QVERIFY(provider.texture());
        QVERIFY(provider.texture()->rhiTexture());
        QVERIFY(provider.texture()->rhiTexture() != wrapper);
        QRhiTexture *resizedWrapper = provider.texture()->rhiTexture();
        frame();
        setBuffer(32, 32);
        QVERIFY(provider.texture()->rhiTexture() != resizedWrapper);
        frame();

        provider.setBuffer(nullptr);
        QVERIFY(!provider.texture());
        frame();

        // Leave a replaced view pending when the render window tears down so
        // finishVulkanRetirements() must drain device resources before QRhi
        // destroys its VkDevice.
        {
            WSGTextureProvider pendingProvider(&window);
            for (int size : {32, 64}) {
                wlr_buffer *buffer = wlr_allocator_create_buffer(
                    allocator, size, size, &formats->formats[0]);
                QVERIFY(buffer);
                pendingProvider.setBuffer(buffer);
                wlr_buffer_drop(buffer);
            }
            pendingProvider.setBuffer(nullptr);
        }
    }

private Q_SLOTS:
    void nativeFramesOnlyCommitTheirOutput()
    {
        WServer server;
        auto *backend = server.attach<WBackend>();
        server.start();
        auto *renderer = WRenderHelper::createRenderer(backend->handle());
        QVERIFY(renderer);
        const auto rendererCleanup = qScopeGuard([&] { wlr_renderer_destroy(renderer); });
        auto *allocator = wlr_allocator_autocreate(backend->handle(), renderer);
        QVERIFY(allocator);
        const auto allocatorCleanup = qScopeGuard([&] { wlr_allocator_destroy(allocator); });
        QVERIFY(wlr_backend_start(backend->handle()));
        const auto outputs = backend->outputList();
        QCOMPARE(outputs.size(), 2);

        WOutputRenderWindow window;
        window.setWidth(128);
        window.setHeight(64);
        window.init(renderer, allocator);
        WOutputViewport a(window.contentItem());
        WOutputViewport b(window.contentItem());
        a.setOutput(outputs[0]);
        b.setOutput(outputs[1]);
        for (int i = 0; i < outputs.size(); ++i) {
            wlr_output_state state;
            wlr_output_state_init(&state);
            const auto stateCleanup = qScopeGuard([&] { wlr_output_state_finish(&state); });
            wlr_output_state_set_custom_mode(&state, 64, 64, i == 0 ? 60000 : 144000);
            wlr_output_state_set_enabled(&state, true);
            QVERIFY(wlr_output_commit_state(outputs[i]->handle(), &state));
        }

        QSignalSpy rendered(&window, &WOutputRenderWindow::renderEnd);
        auto prepare = [&] {
            // Both outputs are dirty and ready. Emit frames explicitly rather
            // than dispatching the headless backend's refresh timers.
            a.update();
            b.update();
            for (auto *output : outputs)
                output->handle()->frame_pending = false;
            rendered.clear();
        };

        prepare();
        wlr_output_send_frame(outputs[0]->handle());
        QCOMPARE(rendered.size(), 1);
        QCOMPARE(qvariant_cast<QList<QPointer<WOutput>>>(rendered.takeFirst().first()),
                 QList<QPointer<WOutput>>{outputs[0]});

        prepare();
        wlr_output_send_frame(outputs[1]->handle());
        QCOMPARE(rendered.size(), 1);
        QCOMPARE(qvariant_cast<QList<QPointer<WOutput>>>(rendered.takeFirst().first()),
                 QList<QPointer<WOutput>>{outputs[1]});

        surfaceFrameDoneTiming(window, server, outputs[0], a);
        cursorCapture(window, a);
        mirrorCursor(window, a, b);
        vulkanCursorSteadyState(window, a);
        vulkanTextureWrapperRecycling(window, allocator, a);
    }
};

int main(int argc, char **argv)
{
    qputenv("WLR_BACKENDS", "headless");
    qputenv("WLR_HEADLESS_OUTPUTS", "2");
    qputenv("QT_QUICK_BACKEND", "software");
    WServer::initializeQPA();
    QGuiApplication app(argc, argv);
    OutputFrameTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "main.moc"
