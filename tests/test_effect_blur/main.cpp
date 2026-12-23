// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include <wbackend.h>
#include <wbufferdumper.h>
#include <wlr_all.h>
#include <woutput.h>
#include <woutputrenderwindow.h>
#include <woutputviewport.h>
#include <wrenderhelper.h>
#include <wserver.h>

#include <QElapsedTimer>
#include <QSGRenderNode>
#include <QSGSimpleTextureNode>
#include <limits>
#include <QGuiApplication>
#include <QImage>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QVariantList>
#include <QVariantMap>

WAYLIB_SERVER_USE_NAMESPACE


class MockWallpaperSurface : public QObject
{
    Q_OBJECT
public:
    explicit MockWallpaperSurface(QObject *parent = nullptr) : QObject(parent) {}
    void emitCommit() { Q_EMIT commit(0); }

Q_SIGNALS:
    void commit(quint32 state);
};

class MockTextureProvider : public QSGTextureProvider
{
    Q_OBJECT
public:
    MockTextureProvider(QQuickWindow *window, const int *pattern)
        : m_window(window), m_pattern(pattern) {}
    ~MockTextureProvider() override
    {
        for (QSGTexture *texture : std::as_const(m_textures))
            delete texture;
    }

    QSGTexture *texture() const override
    {
        if (!m_texture || m_texturePattern != *m_pattern) {
            const int pattern = *m_pattern;
            QImage image(200, 120, QImage::Format_RGB32);
            if (pattern == 1) {
                image.fill(QColor("#e0a020"));
            } else if (pattern == 2) {
                image.fill(QColor("#20c0e0"));
            } else {
                for (int x = 0; x < image.width(); ++x) {
                    const QColor color = (x / 10) % 2 ? QColor("#f0e0d0")
                                                      : QColor("#203040");
                    for (int y = 0; y < image.height(); ++y)
                        image.setPixelColor(x, y, color);
                }
            }
            m_texture = m_window
                ? m_window->createTextureFromImage(image, QQuickWindow::TextureIsOpaque)
                : nullptr;
            if (m_texture) {
                m_texture->setFiltering(QSGTexture::Linear);
                m_textures.append(m_texture);
            }
            m_texturePattern = pattern;
        }
        return m_texture;
    }

    void invalidate()
    {
        m_texturePattern = -1;
        Q_EMIT textureChanged();
    }

private:
    QQuickWindow *m_window = nullptr;
    const int *m_pattern = nullptr;
    mutable QSGTexture *m_texture = nullptr;
    mutable int m_texturePattern = -1;
    mutable QList<QSGTexture *> m_textures;
};

class MockWallpaper : public QQuickItem
{
    Q_OBJECT
    Q_PROPERTY(QVariant output READ output WRITE setOutput NOTIFY outputChanged)
    Q_PROPERTY(QVariant workspace READ workspace WRITE setWorkspace NOTIFY workspaceChanged)
    Q_PROPERTY(QObject *surface READ surface NOTIFY surfaceChanged)
    Q_PROPERTY(int calls READ calls CONSTANT)
public:
    explicit MockWallpaper(QQuickItem *parent = nullptr)
        : QQuickItem(parent)
        , m_surface(new MockWallpaperSurface(this))
    {
        setFlag(ItemHasContents);
        setImplicitSize(200, 120);
    }
    ~MockWallpaper() override { delete m_provider; }

    QVariant output() const { return m_output; }
    void setOutput(const QVariant &output) { m_output = output; Q_EMIT outputChanged(); }
    QVariant workspace() const { return m_workspace; }
    void setWorkspace(const QVariant &workspace) { m_workspace = workspace; Q_EMIT workspaceChanged(); }
    QObject *surface() const { return m_surface; }
    int calls() const { return m_calls.loadRelaxed(); }

    Q_INVOKABLE void setPattern(int pattern)
    {
        m_pattern = pattern;
        if (m_provider)
            m_provider->invalidate();
        update();
    }
    Q_INVOKABLE void commitSurface()
    {
        if (m_provider)
            m_provider->invalidate();
        update();
        m_surface->emitCommit();
    }
    Q_INVOKABLE void replaceSurface()
    {
        auto *next = new MockWallpaperSurface(this);
        delete m_surface;
        m_surface = next;
        if (m_provider)
            m_provider->invalidate();
        update();
        Q_EMIT surfaceChanged();
    }

    bool isTextureProvider() const override { return true; }
    QSGTextureProvider *textureProvider() const override
    {
        if (!m_provider)
            m_provider = new MockTextureProvider(window(), &m_pattern);
        return m_provider;
    }

    struct Node final : public QSGRenderNode {
        explicit Node(QAtomicInt *calls) : calls(calls) {}
        void render(const RenderState *) override { calls->fetchAndAddRelaxed(1); }
        RenderingFlags flags() const override { return NoExternalRendering; }
        QRectF rect() const override { return QRectF(0, 0, 200, 120); }
        QAtomicInt *calls;
    };

    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override
    {
        auto *group = old;
        if (!group) {
            group = new QSGNode;
            auto *textureNode = new QSGSimpleTextureNode;
            textureNode->setOwnsTexture(false);
            group->appendChildNode(textureNode);
            auto *counter = new Node(&m_calls);
            group->appendChildNode(counter);
        }
        auto *textureNode = static_cast<QSGSimpleTextureNode *>(group->firstChild());
        textureNode->setTexture(textureProvider()->texture());
        textureNode->setFiltering(smooth() ? QSGTexture::Linear : QSGTexture::Nearest);
        textureNode->setRect(boundingRect());
        return group;
    }

Q_SIGNALS:
    void outputChanged();
    void workspaceChanged();
    void surfaceChanged();

private:
    QVariant m_output;
    QVariant m_workspace;
    int m_pattern = 0;
    MockWallpaperSurface *m_surface = nullptr;
    mutable MockTextureProvider *m_provider = nullptr;
    QAtomicInt m_calls;
};

class BlurEffectTest : public QObject
{
    Q_OBJECT

private:
    static QVariantList rects(std::initializer_list<QRectF> list)
    {
        QVariantList result;
        for (const QRectF &r : list) {
            QVariantMap map;
            map.insert(QStringLiteral("x"), r.x());
            map.insert(QStringLiteral("y"), r.y());
            map.insert(QStringLiteral("width"), r.width());
            map.insert(QStringLiteral("height"), r.height());
            result.append(map);
        }
        return result;
    }

    WServer *m_server = nullptr;
    WBackend *m_backend = nullptr;
    wlr_renderer *m_renderer = nullptr;
    wlr_allocator *m_allocator = nullptr;
    WOutput *m_output = nullptr;
    WOutput *m_output2 = nullptr;
    std::unique_ptr<WOutputRenderWindow> m_window;
    std::unique_ptr<WOutputViewport> m_viewport;
    std::unique_ptr<WOutputViewport> m_viewport2;
    std::unique_ptr<QQmlEngine> m_engine;
    std::unique_ptr<QQuickItem> m_scene;

    void setupServer()
    {
        m_server = new WServer();
        m_backend = m_server->attach<WBackend>();
        m_server->start();
        m_renderer = WRenderHelper::createRenderer(m_backend->handle());
        if (!m_renderer)
            return;
        m_allocator = wlr_allocator_autocreate(m_backend->handle(), m_renderer);
        if (!m_allocator || !wlr_backend_start(m_backend->handle()))
            return;
        m_output = m_backend->outputList().first();
        m_window = std::make_unique<WOutputRenderWindow>();
        m_window->setColor(Qt::black);
        m_window->setWidth(200);
        m_window->setHeight(120);
        m_window->init(m_renderer, m_allocator);
        m_viewport = std::make_unique<WOutputViewport>(m_window->contentItem());
        m_viewport->setOutput(m_output);
        wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_custom_mode(&state, 200, 120, 60000);
        wlr_output_state_set_enabled(&state, true);
        wlr_output_commit_state(m_output->handle(), &state);
        wlr_output_state_finish(&state);

        const auto outputs = m_backend->outputList();
        if (outputs.size() > 1) {
            m_output2 = outputs.at(1);
            wlr_output_state_init(&state);
            wlr_output_state_set_custom_mode(&state, 200, 120, 60000);
            wlr_output_state_set_enabled(&state, true);
            wlr_output_commit_state(m_output2->handle(), &state);
            wlr_output_state_finish(&state);
            m_viewport2 = std::make_unique<WOutputViewport>(m_window->contentItem());
            m_viewport2->setOutput(m_output2);
            m_viewport2->setSize(QSizeF(200, 120));
        }
    }

    void teardownServer()
    {
        m_scene.reset();
        m_engine.reset();
        m_viewport2.reset();
        m_viewport.reset();
        m_window.reset();
        if (m_allocator)
            wlr_allocator_destroy(m_allocator);
        if (m_renderer)
            wlr_renderer_destroy(m_renderer);
        delete m_server;
        m_server = nullptr;
    }

    bool createScene(const QString &name = QStringLiteral("BlurScene"))
    {
        m_scene.reset();
        m_engine = std::make_unique<QQmlEngine>();
        m_engine->addImportPath(QStringLiteral(SOURCE_DIR "/tests/test_effect_blur/imports"));
        m_engine->addImportPath(QStringLiteral(TEST_BLUR_IMPORT_PATH));
        QQmlComponent component(m_engine.get(),
            QUrl(QStringLiteral("qrc:/qt/qml/TestBlur/%1.qml").arg(name)));
        if (!component.isReady()) {
            qWarning() << component.errorString();
            return false;
        }
        m_scene.reset(qobject_cast<QQuickItem *>(component.create()));
        if (m_scene)
            m_scene->setParentItem(m_window->contentItem());
        return m_scene != nullptr;
    }

    void renderOnly()
    {
        if (!m_output || !m_viewport || !m_window)
            return;
        m_output->handle()->frame_pending = false;
        m_window->render(m_viewport.get(), true);
    }

    QImage renderFrame()
    {
        renderOnly();
        if (!m_output || !m_viewport || !m_window)
            return {};
        QImage image;
        if (WBufferDumper::dumpBufferToImage(m_viewport->lastBuffer(),
                                             m_output->renderer(), image)
            != WBufferDumper::DumpResult::Success) {
            return {};
        }
        return image;
    }

    QImage renderFrameFor(WOutput *output, WOutputViewport *viewport)
    {
        if (!output || !viewport || !m_window)
            return {};
        output->handle()->frame_pending = false;
        m_window->render(viewport, true);
        QImage image;
        if (WBufferDumper::dumpBufferToImage(viewport->lastBuffer(),
                                             output->renderer(), image)
            != WBufferDumper::DumpResult::Success) {
            return {};
        }
        return image;
    }

private Q_SLOTS:
    void initTestCase()
    {
        setupServer();
        QVERIFY(m_window != nullptr);
    }

    void cleanupTestCase()
    {
        teardownServer();
    }

    void init()
    {
        QVERIFY(createScene());
    }

    void cleanup()
    {
        m_scene.reset();
        m_engine.reset();
    }

    void regionGeometryAndRevision()
    {
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QVERIFY(blur);
        QCOMPARE(blur->property("validRegionRects").toList().size(), 0);
        QCOMPARE(blur->property("useRegionMask").toBool(), false);
        QCOMPARE(blur->property("renderBounds").toRectF(), QRectF(0, 0, 200, 120));

        // Single rect uses the direct clip path.
        blur->setProperty("blurRegionRects", rects({ QRectF(40, 30, 80, 50) }));
        QCOMPARE(blur->property("validRegionRects").toList().size(), 1);
        QCOMPARE(blur->property("useRegionMask").toBool(), true);
        QCOMPARE(blur->property("useSingleRegionClip").toBool(), true);
        QCOMPARE(blur->property("useMultiRegionMask").toBool(), false);
        QCOMPARE(blur->property("regionBounds").toRectF(), QRectF(40, 30, 80, 50));
        QCOMPARE(blur->property("renderBounds").toRectF(), QRectF(24, 14, 112, 82));
        blur->setProperty("radius", 18);
        QCOMPARE(blur->property("clipTraditionalBlur").toBool(), false);
        blur->setProperty("blurRegionRects", rects({ QRectF(0, 0, 30, 20) }));
        QCOMPARE(blur->property("clipTraditionalBlur").toBool(), true);

        // Two valid rects switch to the mask path.
        blur->setProperty("blurRegionRects",
                          rects({ QRectF(10, 10, 20, 20), QRectF(120, 70, 30, 20) }));
        QCOMPARE(blur->property("useSingleRegionClip").toBool(), false);
        QCOMPARE(blur->property("useMultiRegionMask").toBool(), true);
        QCOMPARE(blur->property("regionBounds").toRectF(), QRectF(10, 10, 140, 80));

        // Malformed entries are ignored; only the valid rect remains.
        QVariantMap nanRect;
        nanRect.insert(QStringLiteral("x"), qQNaN());
        nanRect.insert(QStringLiteral("y"), 0.0);
        nanRect.insert(QStringLiteral("width"), 10.0);
        nanRect.insert(QStringLiteral("height"), 10.0);
        QVariantMap negativeRect;
        negativeRect.insert(QStringLiteral("x"), 0.0);
        negativeRect.insert(QStringLiteral("y"), 0.0);
        negativeRect.insert(QStringLiteral("width"), -4.0);
        negativeRect.insert(QStringLiteral("height"), 10.0);
        QVariantList malformed;
        malformed << nanRect << negativeRect << QVariant(QVariantMap{})
                  << rects({ QRectF(5, 6, 7, 8) }).first();
        blur->setProperty("blurRegionRects", malformed);
        QCOMPARE(blur->property("validRegionRects").toList().size(), 1);
        QCOMPARE(blur->property("useSingleRegionClip").toBool(), true);
        QCOMPARE(blur->property("singleRegion").toRectF(), QRectF(5, 6, 7, 8));

        // A non-list value falls back to the full-surface path.
        blur->setProperty("blurRegionRects", 42);
        QCOMPARE(blur->property("validRegionRects").toList().size(), 0);
        QCOMPARE(blur->property("useRegionMask").toBool(), false);

        // Completely outside the root: empty render area unloads the blitter.
        blur->setProperty("blurRegionRects", rects({ QRectF(400, 300, 20, 20) }));
        QCOMPARE(blur->property("renderBounds").toRectF(), QRectF(0, 0, 0, 0));
        QCOMPARE(blur->property("hasRenderArea").toBool(), false);

        // coversSurface bypasses the mask even with rects present.
        blur->setProperty("blurRegionRects", rects({ QRectF(0, 0, 200, 120) }));
        blur->setProperty("blurRegionCoversSurface", true);
        QCOMPARE(blur->property("useRegionMask").toBool(), false);
        QCOMPARE(blur->property("renderBounds").toRectF(), QRectF(0, 0, 200, 120));
        blur->setProperty("blurRegionCoversSurface", false);

        // contentRevision advances for geometry and parameter changes.
        const int revision = blur->property("contentRevision").toInt();
        blur->setProperty("blurRegionRects", rects({ QRectF(12, 12, 40, 30) }));
        QVERIFY(blur->property("contentRevision").toInt() > revision);
        const int revision2 = blur->property("contentRevision").toInt();
        blur->setProperty("blurAmount", 0.75);
        QVERIFY(blur->property("contentRevision").toInt() > revision2);
        const int revision3 = blur->property("contentRevision").toInt();
        blur->setProperty("blurEnabled", false);
        QVERIFY(blur->property("contentRevision").toInt() > revision3);
        const QString signature = blur->property("contentSignature").toString();
        QVERIFY(!signature.contains(QStringLiteral("{")));
        QVERIFY(signature.contains(QStringLiteral("12,12,40,30")));
    }

    void singleRegionClipRendersOnlyRegion()
    {
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QVERIFY(blur);
        blur->setProperty("blurRegionRects", rects({ QRectF(40, 30, 80, 50) }));
        const QImage image = renderFrame();
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(200, 120));
        const auto stripe = [](int x) {
            return QColor((x / 10) % 2 ? QStringLiteral("#f0e0d0")
                                       : QStringLiteral("#203040"));
        };
        const QColor outside = image.pixelColor(5, 5);
        const QColor inside = image.pixelColor(80, 55);
        // The backdrop is untouched outside the region.
        QCOMPARE(outside, stripe(5));
        // Inside the region the desaturated blur differs from the raw stripes.
        QVERIFY(inside != stripe(80));
        QVERIFY(inside.red() > 30 && inside.blue() > 30);
        QVERIFY(qAbs(inside.red() - inside.blue()) < 40);

        // Moving the single region moves the direct clip and repairs the old
        // and new footprints in one frame.
        blur->setProperty("blurRegionRects", rects({ QRectF(100, 40, 50, 40) }));
        const QImage moved = renderFrame();
        QVERIFY(!moved.isNull());
        QCOMPARE(moved.pixelColor(80, 55), stripe(80));
        QVERIFY(moved.pixelColor(125, 60) != stripe(125));

        // Out-of-root region unloads the effect; backdrop stays visible.
        blur->setProperty("blurRegionRects", rects({ QRectF(500, 500, 20, 20) }));
        const QImage outsideImage = renderFrame();
        QVERIFY(!outsideImage.isNull());
        QCOMPARE(outsideImage.pixelColor(80, 55), stripe(80));
        QCOMPARE(outsideImage.pixelColor(5, 5), stripe(5));

        // Malformed rect list falls back to a full-surface effect.
        QVariantList malformed;
        QVariantMap bad;
        bad.insert(QStringLiteral("x"), 0.0);
        bad.insert(QStringLiteral("y"), 0.0);
        bad.insert(QStringLiteral("width"), 0.0);
        bad.insert(QStringLiteral("height"), 10.0);
        malformed << bad;
        blur->setProperty("blurRegionRects", malformed);
        const QImage fullImage = renderFrame();
        QVERIFY(!fullImage.isNull());
        QVERIFY(fullImage.pixelColor(5, 5) != stripe(5));
    }

    void multiRegionMaskRendersUnion()
    {
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QVERIFY(blur);
        blur->setProperty("blurRegionRects",
                          rects({ QRectF(10, 10, 30, 20), QRectF(150, 80, 30, 20) }));
        QCOMPARE(blur->property("useMultiRegionMask").toBool(), true);
        const QImage image = renderFrame();
        QVERIFY(!image.isNull());
        const auto stripe = [](int x) {
            return QColor((x / 10) % 2 ? QStringLiteral("#f0e0d0")
                                       : QStringLiteral("#203040"));
        };
        QCOMPARE(image.pixelColor(5, 5), stripe(5));
        QCOMPARE(image.pixelColor(100, 50), stripe(100));
        QVERIFY(image.pixelColor(25, 20) != stripe(25));
        QVERIFY(image.pixelColor(165, 90) != stripe(165));

        // Moving the disjoint rects updates both the mask texture and the
        // masked effect without waiting for another frame.
        blur->setProperty("blurRegionRects",
                          rects({ QRectF(50, 50, 20, 20), QRectF(170, 10, 20, 20) }));
        const QImage moved = renderFrame();
        QVERIFY(!moved.isNull());
        QCOMPARE(moved.pixelColor(25, 20), stripe(25));
        QCOMPARE(moved.pixelColor(165, 90), stripe(165));
        QVERIFY(moved.pixelColor(60, 60) != stripe(60));
        QVERIFY(moved.pixelColor(180, 20) != stripe(180));

        // coversSurface bypasses the mask and blurs the full surface.
        blur->setProperty("blurRegionCoversSurface", true);
        const QImage full = renderFrame();
        QVERIFY(!full.isNull());
        QVERIFY(full.pixelColor(100, 50) != stripe(100));
        QVERIFY(full.pixelColor(5, 5) != stripe(5));
    }

    void cachedBlurForegroundUpdateMatchesFullRedraw()
    {
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QObject *config = m_scene->property("config").value<QObject *>();
        QVERIFY(blur && config);
        blur->setProperty("radius", 12);
        blur->setProperty("frameRect", QRectF(0, 0, 200, 120));
        config->setProperty("blurStrength", 60);
        config->setProperty("blurAmount", 0.6);
        m_scene->setProperty("movingInFront", true);

        const auto stripe = [](int x) {
            return QColor((x / 10) % 2 ? QStringLiteral("#f0e0d0")
                                       : QStringLiteral("#203040"));
        };
        for (int i = 0; i < 4; ++i) {
            m_scene->setProperty("movingX", 20 + i * 3);
            m_scene->setProperty("movingY", 30 + i * 2);
            m_scene->setProperty("tick", i);
            renderOnly();
        }

        m_scene->setProperty("movingX", 120);
        m_scene->setProperty("movingY", 50);
        m_scene->setProperty("tick", 2);
        const QImage partial = renderFrame();
        QVERIFY(!partial.isNull());
        QCOMPARE(partial.pixelColor(0, 0), stripe(0));
        QCOMPARE(partial.pixelColor(199, 119), stripe(199));
        QVERIFY(partial.pixelColor(100, 60) != stripe(100));

        m_window->invalidateOutputContents();
        const QImage full = renderFrame();
        QVERIFY(!full.isNull());
        QCOMPARE(partial, full);

        // Move the foreground over a still-valid cached blur. The vacated
        // spot must reveal the cached blurred backdrop, and the result must
        // match a forced full redraw at the same state.
        m_scene->setProperty("movingX", 40);
        m_scene->setProperty("movingY", 70);
        m_scene->setProperty("tick", 3);
        const QImage movedPartial = renderFrame();
        QVERIFY(!movedPartial.isNull());
        QVERIFY(movedPartial != partial);
        QCOMPARE(movedPartial.pixelColor(45, 73), QColor(Qt::white));
        QVERIFY(movedPartial.pixelColor(123, 52) != QColor(Qt::white));

        m_window->invalidateOutputContents();
        const QImage movedFull = renderFrame();
        QVERIFY(!movedFull.isNull());
        QCOMPARE(movedPartial, movedFull);
    }

    void cachedBlurBackdropUpdateMatchesFullRedraw()
    {
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QObject *config = m_scene->property("config").value<QObject *>();
        QVERIFY(blur && config);
        blur->setProperty("radius", 12);
        blur->setProperty("frameRect", QRectF(0, 0, 200, 120));
        config->setProperty("blurStrength", 60);
        config->setProperty("blurAmount", 0.6);
        m_scene->setProperty("movingInFront", false);

        for (int i = 0; i < 4; ++i) {
            m_scene->setProperty("movingX", 20 + i * 2);
            m_scene->setProperty("movingY", 30 + i * 2);
            m_scene->setProperty("tick", i);
            renderOnly();
        }
        m_scene->setProperty("movingX", 96);
        m_scene->setProperty("movingY", 44);
        m_scene->setProperty("tick", 3);
        const QImage partial = renderFrame();
        QVERIFY(!partial.isNull());
        m_window->invalidateOutputContents();
        const QImage full = renderFrame();
        QVERIFY(!full.isNull());
        QCOMPARE(partial, full);

        // Change only the effect parameters: the cached blur must invalidate
        // and the incremental frame must match a full redraw.
        config->setProperty("blurStrength", 32);
        const QImage changedPartial = renderFrame();
        QVERIFY(!changedPartial.isNull());
        QVERIFY(changedPartial != partial);
        m_window->invalidateOutputContents();
        const QImage changedFull = renderFrame();
        QVERIFY(!changedFull.isNull());
        QCOMPARE(changedPartial, changedFull);
    }

    void transformedBlurUpdateMatchesFullRedraw()
    {
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QObject *config = m_scene->property("config").value<QObject *>();
        QVERIFY(blur && config);
        blur->setProperty("radius", 12);
        blur->setProperty("frameRect", QRectF(0, 0, 200, 120));
        config->setProperty("blurStrength", 60);
        config->setProperty("blurAmount", 0.6);
        blur->setTransformOriginPoint(QPointF(100, 60));
        blur->setRotation(15);
        blur->setScale(0.75);
        m_scene->setProperty("movingInFront", true);

        for (int i = 0; i < 4; ++i) {
            m_scene->setProperty("movingX", 20 + i * 3);
            m_scene->setProperty("movingY", 30 + i * 2);
            m_scene->setProperty("tick", i);
            renderOnly();
        }
        m_scene->setProperty("movingX", 90);
        m_scene->setProperty("movingY", 48);
        m_scene->setProperty("tick", 2);
        const QImage partial = renderFrame();
        QVERIFY(!partial.isNull());
        m_window->invalidateOutputContents();
        const QImage full = renderFrame();
        QVERIFY(!full.isNull());
        QCOMPARE(partial, full);

        m_scene->setProperty("movingX", 56);
        m_scene->setProperty("movingY", 64);
        m_scene->setProperty("tick", 3);
        const QImage movedPartial = renderFrame();
        QVERIFY(!movedPartial.isNull());
        QVERIFY(movedPartial != partial);
        m_window->invalidateOutputContents();
        const QImage movedFull = renderFrame();
        QVERIFY(!movedFull.isNull());
        QCOMPARE(movedPartial, movedFull);
    }

    void multiOutputBlurRendersConsistently()
    {
        if (!m_output2 || !m_viewport2)
            QSKIP("second headless output unavailable");
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QObject *config = m_scene->property("config").value<QObject *>();
        QVERIFY(blur && config);
        blur->setProperty("radius", 12);
        blur->setProperty("frameRect", QRectF(0, 0, 200, 120));
        config->setProperty("blurStrength", 60);
        config->setProperty("blurAmount", 0.6);
        m_scene->setProperty("movingInFront", true);

        for (int i = 0; i < 4; ++i) {
            m_window->invalidateOutputContents();
            m_scene->setProperty("movingX", 20 + i * 3);
            m_scene->setProperty("movingY", 30 + i * 2);
            m_scene->setProperty("tick", i);
            QVERIFY(!renderFrameFor(m_output, m_viewport.get()).isNull());
            QVERIFY(!renderFrameFor(m_output2, m_viewport2.get()).isNull());
        }

        m_scene->setProperty("movingX", 90);
        m_scene->setProperty("movingY", 48);
        m_scene->setProperty("tick", 2);
        m_window->invalidateOutputContents();
        const QImage first = renderFrameFor(m_output, m_viewport.get());
        m_window->invalidateOutputContents();
        const QImage second = renderFrameFor(m_output2, m_viewport2.get());
        QVERIFY(!first.isNull());
        QVERIFY(!second.isNull());
        QCOMPARE(first, second);
    }

    void clippedBlurUpdateMatchesFullRedraw()
    {
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QObject *config = m_scene->property("config").value<QObject *>();
        QVERIFY(blur && config);
        blur->setProperty("radius", 12);
        blur->setProperty("frameRect", QRectF(0, 0, 200, 120));
        config->setProperty("blurStrength", 60);
        config->setProperty("blurAmount", 0.6);
        m_scene->setProperty("movingInFront", true);
        m_scene->setTransformOriginPoint(QPointF(100, 60));
        m_scene->setRotation(12);
        m_scene->setClip(true);

        for (int i = 0; i < 4; ++i) {
            m_scene->setProperty("movingX", 20 + i * 3);
            m_scene->setProperty("movingY", 30 + i * 2);
            m_scene->setProperty("tick", i);
            renderOnly();
        }
        m_scene->setProperty("movingX", 90);
        m_scene->setProperty("movingY", 48);
        m_scene->setProperty("tick", 2);
        const QImage partial = renderFrame();
        QVERIFY(!partial.isNull());
        m_window->invalidateOutputContents();
        const QImage full = renderFrame();
        QVERIFY(!full.isNull());
        QCOMPARE(partial, full);

        m_scene->setProperty("movingX", 56);
        m_scene->setProperty("movingY", 64);
        m_scene->setProperty("tick", 3);
        const QImage movedPartial = renderFrame();
        QVERIFY(!movedPartial.isNull());
        QVERIFY(movedPartial != partial);
        m_window->invalidateOutputContents();
        const QImage movedFull = renderFrame();
        QVERIFY(!movedFull.isNull());
        QCOMPARE(movedPartial, movedFull);
    }

    void subrectBlurUpdateMatchesFullRedraw()
    {
        QVERIFY(createScene(QStringLiteral("BlurSubviewScene")));
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QObject *config = m_scene->property("config").value<QObject *>();
        QVERIFY(blur && config);
        blur->setProperty("radius", 12);
        config->setProperty("blurStrength", 60);
        config->setProperty("blurAmount", 0.6);
        m_scene->setProperty("movingInFront", true);

        for (int i = 0; i < 4; ++i) {
            m_scene->setProperty("movingX", 70 + i * 2);
            m_scene->setProperty("movingY", 40 + i * 2);
            m_scene->setProperty("tick", i);
            renderOnly();
        }
        m_scene->setProperty("movingX", 90);
        m_scene->setProperty("movingY", 50);
        m_scene->setProperty("tick", 2);
        const QImage partial = renderFrame();
        QVERIFY(!partial.isNull());
        QVERIFY(partial.pixelColor(95, 53) == QColor(Qt::white));

        m_window->invalidateOutputContents();
        const QImage full = renderFrame();
        QVERIFY(!full.isNull());
        QCOMPARE(partial, full);
    }

    void subrectBlurClampsToItemBounds()
    {
        QVERIFY(createScene(QStringLiteral("BlurSubviewScene")));
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QObject *config = m_scene->property("config").value<QObject *>();
        QVERIFY(blur && config);
        blur->setProperty("radius", 0);
        config->setProperty("blurStrength", 60);
        config->setProperty("blurAmount", 0.6);
        m_scene->setProperty("movingInFront", false);
        m_scene->setProperty("tick", 0);

        // Place the white backdrop square just outside the blur item's left
        // edge. A direct canvas sample must clamp at the item bounds instead of
        // reading neighboring canvas pixels outside the copied region.
        m_scene->setProperty("movingX", 40);
        m_scene->setProperty("movingY", 50);
        m_window->invalidateOutputContents();
        const QImage nearImage = renderFrame();
        QVERIFY(!nearImage.isNull());

        m_scene->setProperty("movingX", 0);
        m_scene->setProperty("movingY", 0);
        m_window->invalidateOutputContents();
        const QImage farImage = renderFrame();
        QVERIFY(!farImage.isNull());

        const QRect interior(51, 31, 98, 58);
        QCOMPARE(nearImage.copy(interior), farImage.copy(interior));
    }

    void launchpadCoverAnimatesWithoutSnapshot()
    {
        QVERIFY(createScene(QStringLiteral("LaunchpadScene")));
        QQuickItem *cover = m_scene->property("cover").value<QQuickItem *>();
        QVERIFY(cover);
        QObject *wrapper = cover->property("wrapper").value<QObject *>();
        QVERIFY(wrapper);
        QObject *desktop = wrapper->property("desktop").value<QObject *>();
        QVERIFY(desktop);
        QObject *config = desktop->property("config").value<QObject *>();
        QVERIFY(config);
        QQuickItem *page = m_scene->property("page").value<QQuickItem *>();
        QVERIFY(page);
        auto *backdrop = cover->findChild<QQuickItem *>(QStringLiteral("launchpadCoverBackdrop"));
        QVERIFY(backdrop);
        auto *cached = cover->findChild<QQuickItem *>(QStringLiteral("launchpadBlurredWallpaper"));
        QVERIFY(cached);
        auto *source = cover->findChild<QQuickItem *>(QStringLiteral("launchpadBlurSource"));
        QVERIFY(source);
        QCOMPARE(cached->property("live").toBool(), false);
        QCOMPARE(cached->property("hideSource").toBool(), true);
        QQuickItem *wallpaperItem = nullptr;
        for (QQuickItem *child : source->childItems()) {
            if (child->objectName() == QStringLiteral("launchpadWallpaper")) {
                wallpaperItem = child;
                break;
            }
        }
        QVERIFY(wallpaperItem);
        QCOMPARE(wallpaperItem->property("smooth").toBool(), true);
        auto *mockWallpaper = qobject_cast<MockWallpaper *>(wallpaperItem);
        QVERIFY(mockWallpaper);

        // Opacity and scale still animate on the mapped cover while the
        // cached wallpaper texture itself is not re-rendered by the motion.
        QCOMPARE(cover->property("opacity").toReal(), 0.0);
        config->setProperty("animationLaunchpadCover", false);
        cover->setProperty("mapped", true);
        QCOMPARE(cover->property("opacity").toReal(), 1.0);
        QCOMPARE(cached->scale(), 1.4);
        cover->setProperty("mapped", false);
        QCOMPARE(cover->property("opacity").toReal(), 0.0);
        QCOMPARE(cached->scale(), 1.0);
        cover->setProperty("mapped", true);
        QCOMPARE(cover->property("opacity").toReal(), 1.0);

        QImage first = renderFrame();
        QVERIFY(!first.isNull());
        auto *tint = cover->findChild<QQuickItem *>(QStringLiteral("launchpadCoverTint"));
        QVERIFY(tint);
        QCOMPARE(tint->opacity(), 0.6);
        // The backdrop is opaque fullscreen, keeping hidden workspace windows
        // cullable even though the cached layer texture itself is not trusted
        // as opaque by the damage graph.
        QCOMPARE(backdrop->size(), QSizeF(200, 120));
        const QColor blurred = first.pixelColor(80, 40);
        const QColor rawEven(0x20, 0x30, 0x40);
        QVERIFY2(blurred.red() > 10 && blurred.red() < 170, qPrintable(blurred.name()));
        QVERIFY(qAbs(blurred.red() - blurred.blue()) < 80);
        QVERIFY(blurred != rawEven);
        const int initialCalls = mockWallpaper->calls();
        QVERIFY(initialCalls > 0);

        // Launcher page animation only redraws the cached texture. It must
        // neither re-render the wallpaper source nor change the cached blur.
        page->setX(page->x() + 7);
        QImage moved = renderFrame();
        QVERIFY(!moved.isNull());
        QCOMPARE(mockWallpaper->calls(), initialCalls);
        QCOMPARE(moved.pixelColor(80, 40), blurred);
        page->setX(page->x() - 7);
        renderFrame();
        QCOMPARE(mockWallpaper->calls(), initialCalls);

        // A wallpaper commit invalidates the cache and updates the cached
        // texture; afterwards page motion is cached again.
        mockWallpaper->setPattern(1);
        mockWallpaper->commitSurface();
        QImage recolored = renderFrame();
        QVERIFY(!recolored.isNull());
        const QColor recoloredPixel = recolored.pixelColor(80, 40);
        QVERIFY(recoloredPixel != blurred);
        QVERIFY(recoloredPixel.red() > 25 && recoloredPixel.red() < 140);
        QVERIFY(recoloredPixel.green() > 15 && recoloredPixel.blue() < 80);
        const int recoloredCalls = mockWallpaper->calls();
        QVERIFY(recoloredCalls > initialCalls);
        page->setX(page->x() + 5);
        renderFrame();
        QCOMPARE(mockWallpaper->calls(), recoloredCalls);

        // Replacing the wallpaper surface must retarget the commit listener
        // and keep deeper commits invalidating the cache too.
        mockWallpaper->replaceSurface();
        renderFrame();
        const int replacedCalls = mockWallpaper->calls();
        QVERIFY(replacedCalls > recoloredCalls);
        mockWallpaper->setPattern(2);
        mockWallpaper->commitSurface();
        QImage replaced = renderFrame();
        QVERIFY(!replaced.isNull());
        const QColor replacedPixel = replaced.pixelColor(80, 40);
        QVERIFY(replacedPixel != recoloredPixel);
        QVERIFY(replacedPixel.blue() > replacedPixel.red());
        QVERIFY(mockWallpaper->calls() > replacedCalls);

        // Blur/glass parameter changes refresh the cache once, not per frame.
        const int beforeBlurChange = mockWallpaper->calls();
        config->setProperty("blurStrength", 32);
        QImage stronger = renderFrame();
        QVERIFY(!stronger.isNull());
        QVERIFY(mockWallpaper->calls() > beforeBlurChange);
        const int strongerCalls = mockWallpaper->calls();
        for (int i = 0; i < 3; ++i) {
            page->setX(page->x() + 1);
            renderFrame();
        }
        QCOMPARE(mockWallpaper->calls(), strongerCalls);

        config->setProperty("glassEnabled", true);
        config->setProperty("glassSaturation", 0.4);
        QImage glass = renderFrame();
        QVERIFY(!glass.isNull());
        QVERIFY(mockWallpaper->calls() > strongerCalls);
        const int glassCalls = mockWallpaper->calls();
        page->setX(page->x() + 1);
        renderFrame();
        QCOMPARE(mockWallpaper->calls(), glassCalls);
        config->setProperty("glassEnabled", false);
        renderFrame();
        QVERIFY(mockWallpaper->calls() > glassCalls);

        // Disabling background effects still refreshes on wallpaper changes
        // and never leaves the cached texture stale.
        const int beforeDisable = mockWallpaper->calls();
        config->setProperty("effectBackground", false);
        renderFrame();
        QVERIFY(mockWallpaper->calls() > beforeDisable);
        config->setProperty("effectBackground", true);
        renderFrame();
        QVERIFY(mockWallpaper->calls() > beforeDisable);

        // With animation enabled the cover scale and opacity interpolate
        // instead of snapping, and finishing the animation does not leave the
        // cache permanently stale.
        config->setProperty("animationLaunchpadCover", false);
        cover->setProperty("mapped", false);
        QCOMPARE(cover->property("opacity").toReal(), 0.0);
        QCOMPARE(cached->scale(), 1.0);
        config->setProperty("animationLaunchpadCover", true);
        cover->setProperty("mapped", true);
        QTest::qWait(150);
        QVERIFY(cached->scale() > 1.0 && cached->scale() < 1.4);
        QVERIFY(cover->property("opacity").toReal() > 0.0
                && cover->property("opacity").toReal() < 1.0);
        QTRY_COMPARE_WITH_TIMEOUT(cached->scale(), 1.4, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(cover->property("opacity").toReal(), 1.0, 2000);
    }

    void blurStressBenchmark()
    {
        if (!qEnvironmentVariableIsSet("WAYLIB_TEST_BENCHMARK"))
            QSKIP("set WAYLIB_TEST_BENCHMARK=1 to run the Blur stress benchmark");
        if (!createScene(QStringLiteral("BlurStressScene")))
            QVERIFY(m_scene);

        const int outWidth = qEnvironmentVariableIsSet("WAYLIB_TEST_BLUR_WIDTH")
            ? qEnvironmentVariableIntValue("WAYLIB_TEST_BLUR_WIDTH") : 800;
        const int outHeight = qEnvironmentVariableIsSet("WAYLIB_TEST_BLUR_HEIGHT")
            ? qEnvironmentVariableIntValue("WAYLIB_TEST_BLUR_HEIGHT") : 600;
        wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_custom_mode(&state, outWidth, outHeight, 60000);
        wlr_output_state_set_enabled(&state, true);
        QVERIFY(wlr_output_commit_state(m_output->handle(), &state));
        wlr_output_state_finish(&state);
        m_window->setWidth(outWidth);
        m_window->setHeight(outHeight);
        m_viewport->setSize(QSizeF(outWidth, outHeight));
        m_scene->setSize(QSizeF(outWidth, outHeight));

        struct Case {
            const char *name;
            int columns;
            int rows;
            int count;
            int radius;
            bool backdrop;
            bool bar;
            bool spot = false;
            bool backgroundEffect = true;
            int blurStrength = 60;
        };
        const QList<Case> cases = {
            { "8x4-radius12-backdrop", 8, 4, 32, 12, true, false },
            { "8x4-radius12-bar", 8, 4, 32, 12, false, true },
            { "8x4-radius12-spot", 8, 4, 32, 12, false, false, true },
            { "8x4-radius0-backdrop", 8, 4, 32, 0, true, false },
            { "8x4-radius0-blur32-backdrop", 8, 4, 32, 0, true, false, false, true, 32 },
            { "8x4-radius0-blur16-backdrop", 8, 4, 32, 0, true, false, false, true, 16 },
            { "1x1-radius0-backdrop", 1, 1, 1, 0, true, false },
            { "1x1-radius12-backdrop", 1, 1, 1, 12, true, false },
            { "8x4-radius12-noblur-bar", 8, 4, 32, 12, false, true, false, true, 0 },
            { "8x4-radius0-noblur-bar", 8, 4, 32, 0, false, true, false, true, 0 },
            { "8x4-radius12-noblur-backdrop", 8, 4, 32, 12, true, false, false, true, 0 },
            { "8x4-radius0-noblur-backdrop", 8, 4, 32, 0, true, false, false, true, 0 },
            { "8x4-radius12-effectoff-bar", 8, 4, 32, 12, false, true, false, false, 0 },
            { "4x2-radius12-backdrop", 4, 2, 8, 12, true, false },
            { "4x2-radius12-bar", 4, 2, 8, 12, false, true },
            { "8x8-radius12-bar", 8, 8, 64, 12, false, true },
            { "8x8-radius12-backdrop", 8, 8, 64, 12, true, false },
            { "16x8-radius12-backdrop", 16, 8, 128, 12, true, false },
            { "16x8-radius12-bar", 16, 8, 128, 12, false, true },
        };
        constexpr int warmupFrames = 4;
        constexpr int frames = 15;
        const QByteArray onlyCase = qgetenv("WAYLIB_TEST_BLUR_ONLY");
        for (const Case &bench : cases) {
            if (!onlyCase.isEmpty() && !QByteArray(bench.name).contains(onlyCase))
                continue;
            m_scene->setProperty("columns", bench.columns);
            m_scene->setProperty("rows", bench.rows);
            m_scene->setProperty("effectCount", bench.count);
            m_scene->setProperty("radius", bench.radius);
            m_scene->setProperty("moveBackdrop", bench.backdrop);
            m_scene->setProperty("foregroundBar", bench.bar);
            m_scene->setProperty("foregroundSpot", bench.spot);
            m_scene->setProperty("backgroundEffect", bench.backgroundEffect);
            m_scene->setProperty("blurStrength", bench.blurStrength);
            qreal best = std::numeric_limits<qreal>::max();
            for (int run = 0; run < 2; ++run) {
                for (int i = 0; i < warmupFrames; ++i) {
                    m_scene->setProperty("tick", i);
                    renderOnly();
                }
                QElapsedTimer timer;
                timer.start();
                for (int i = 0; i < frames; ++i) {
                    m_scene->setProperty("tick", i + 1);
                    renderOnly();
                }
                best = qMin(best, timer.nsecsElapsed() / 1e6 / frames);
            }
            qInfo("BLURSTRESS %-26s %.3f ms/frame", bench.name, best);
        }
    }

    void blurBenchmark()
    {
        if (!qEnvironmentVariableIsSet("WAYLIB_TEST_BENCHMARK"))
            QSKIP("set WAYLIB_TEST_BENCHMARK=1 to run the Blur render benchmark");
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QVERIFY(blur);
        // Benchmark at a realistic output size so effect cost dominates the
        // fixed compositor frame overhead.
        wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_custom_mode(&state, 800, 600, 60000);
        wlr_output_state_set_enabled(&state, true);
        QVERIFY(wlr_output_commit_state(m_output->handle(), &state));
        wlr_output_state_finish(&state);
        m_window->setWidth(800);
        m_window->setHeight(600);
        m_viewport->setSize(QSizeF(800, 600));
        m_scene->setSize(QSizeF(800, 600));

        struct Case {
            const char *name;
            QVariantList rects;
            bool enabled;
            int movingX;
            int movingY;
            bool foreground = false;
        };
        const QVariantList none;
        const QList<Case> cases = {
            { "full-surface", none, true, 130, 130 },
            { "single-rect-clip", rects({ QRectF(100, 100, 120, 100) }), true, 130, 130 },
            { "multi-rect-mask", rects({ QRectF(100, 100, 50, 100),
                                         QRectF(170, 100, 50, 100) }), true, 130, 130 },
            { "foreground-only", rects({ QRectF(100, 100, 120, 100) }), true, 130, 130, true },
            { "out-of-root", rects({ QRectF(900, 700, 20, 20) }), true, 130, 130 },
            { "effect-disabled", none, false, 130, 130 },
        };
        constexpr int warmupFrames = 5;
        constexpr int frames = 60;
        for (const Case &bench : cases) {
            blur->setProperty("effectEnabled", bench.enabled);
            blur->setProperty("blurRegionRects", bench.rects);
            m_scene->setProperty("movingX", bench.movingX);
            m_scene->setProperty("movingY", bench.movingY);
            m_scene->setProperty("movingInFront", bench.foreground);
            qreal best = std::numeric_limits<qreal>::max();
            for (int run = 0; run < 3; ++run) {
                for (int i = 0; i < warmupFrames; ++i) {
                    m_scene->setProperty("tick", i);
                    renderOnly();
                }
                QElapsedTimer timer;
                timer.start();
                for (int i = 0; i < frames; ++i) {
                    m_scene->setProperty("tick", i);
                    renderOnly();
                }
                best = qMin(best, timer.nsecsElapsed() / 1e6 / frames);
            }
            qInfo("BLURBENCH %-18s %.3f ms/frame", bench.name, best);
        }
    }

    void glassOnlyAndMultiEffectPaths()
    {
        QQuickItem *blur = m_scene->property("blur").value<QQuickItem *>();
        QObject *config = m_scene->property("config").value<QObject *>();
        QVERIFY(blur && config);
        config->setProperty("glassEnabled", true);
        config->setProperty("blurStrength", 0);
        blur->setProperty("blurRegionRects", rects({ QRectF(30, 20, 100, 70) }));
        const QImage glassOnly = renderFrame();
        QVERIFY(!glassOnly.isNull());
        // Enabling a colour pre-pass instantiates the MultiEffect Loader;
        // disabling it again must restore the direct glass-only output.
        config->setProperty("glassSaturation", 0.6);
        const QImage adjusted = renderFrame();
        QVERIFY(!adjusted.isNull());
        QVERIFY(glassOnly != adjusted);
        config->setProperty("glassSaturation", 0.0);
        const QImage restored = renderFrame();
        QVERIFY(!restored.isNull());
        QCOMPARE(restored, glassOnly);
    }
};

int main(int argc, char **argv)
{
    qputenv("WLR_BACKENDS", "headless");
    qputenv("WLR_HEADLESS_OUTPUTS", "2");
    if (qgetenv("WLR_RENDERER") == "vulkan" && !WRenderHelper::hasVulkanSupport())
        return 77;
    WServer::initializeQPA();
    if (qgetenv("WLR_RENDERER") == "vulkan")
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
    else
        QGuiApplication::setAttribute(Qt::AA_UseOpenGLES);
    QGuiApplication app(argc, argv);
    qmlRegisterType<MockWallpaper>("TestBlur", 1, 0, "MockWallpaper");
    WRenderHelper::setupRendererBackend();
    BlurEffectTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "main.moc"
