// Copyright (C) 2023-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include <QDebug>
#include <QVarLengthArray>

#include "wrenderhelper.h"
#include "wbufferdumper.h"
#include "wrenderbufferblitter.h"
#include "wayliblogging.h"
#include "wrenderbuffernode_p.h"
#include "wbufferrenderer_p.h"
#include "wglobal.h"
#include "wpointer.h"
#include "wqmlhelper_p.h"
#include "platformplugin/types.h"
#include "private/wprivateaccessor_p.h"
#include "wsgbatchrenderer_p.h"
#include "utils/private/wvulkantrace_p.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRunnable>
#include <QScopeGuard>
#include <QSGImageNode>
#include <QQmlContext>
#include <QRegularExpression>
#include <QSGTransformNode>
#include <QtQml/qqml.h>

#include <private/qquickitem_p.h>
#include <private/qsgplaintexture_p.h>
#include <private/qrhi_p.h>
#include <private/qsgrenderer_p.h>
#include <private/qsgdefaultrendercontext_p.h>
#include <private/qsgrhisupport_p.h>
#include <private/qsgmaterialshader_p.h>
#include <private/qquickrendercontrol_p.h>
#include <qobjectdefs.h>

#include <algorithm>
#include <cmath>
#include <memory>

#if QT_VERSION < QT_VERSION_CHECK(6, 12, 0)
#error "Waylib requires Qt 6.12 or newer"
#endif

// QSGRenderer: access protected render stages and private bit-field members
// m_changed_emitted/m_is_rendering.
//
// preprocess() and render() are protected virtual functions — the template
// accessor [temp.explicit]/12 trick legally bypasses access control here too.
//
// m_changed_emitted and m_is_rendering are private bit fields packed into a
// single uint that immediately follows m_nodes_dont_preprocess. Use
// W_DECLARE_PRIVATE_BITFIELD to reach that storage unit via memory arithmetic.
//   Declaration order → bit position (GCC/Clang little-endian LSB-first):
//     m_changed_emitted : 1  → bit 0
//     m_is_rendering    : 1  → bit 1
W_DECLARE_PRIVATE_METHOD(QSGRenderer_preprocess_tag, QSGRenderer, preprocess, void);
W_DECLARE_PRIVATE_METHOD(QSGRenderer_render_tag, QSGRenderer, render, void);
W_DECLARE_PRIVATE_BITFIELD(QSGRenderer_m_nodes_dont_preprocess_tag,
                           QSGRenderer, m_nodes_dont_preprocess,
                           QSet<QSGNode *>, uint);
static constexpr unsigned k_m_changed_emitted_bit = 0;
static constexpr unsigned k_m_is_rendering_bit    = 1;

// Compile-time layout verification.
//
// W_DECLARE_PRIVATE_BITFIELD already checks at compile time that
// m_nodes_dont_preprocess exists in QSGRenderer with the correct type.
// What it cannot verify is whether the bit fields still immediately follow
// that member in the class layout.
//
// Since the bit fields are the last members of QSGRenderer (Qt 6.11.1,
// qsgrenderer_p.h:137–144), any insertion or reordering of members changes
// sizeof(QSGRenderer).  We assert the known size as a layout fingerprint.
// If this fires, diff qsgrenderer_p.h and update the accessor + constant below.
//
// Verified: Qt 6.11.1, x86_64 Linux.
#if defined(Q_PROCESSOR_X86_64) && (defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD))
static_assert(sizeof(QSGRenderer) == 432,
    "QSGRenderer size changed — review qsgrenderer_p.h and update the bit-field accessor");
#endif

static inline void rendererPreprocess(QSGRenderer *r) {
    W_PRIVATE_CALL(*r, QSGRenderer_preprocess_tag{});
}
static inline void rendererRender(QSGRenderer *r) {
    W_PRIVATE_CALL(*r, QSGRenderer_render_tag{});
}

WAYLIB_SERVER_BEGIN_NAMESPACE

class Q_DECL_HIDDEN DataManagerBase : public QObject
{
public:
    mutable QAtomicInt ref;

    explicit DataManagerBase(QQuickWindow *owner)
        : QObject(owner)
    {
        Q_ASSERT(owner->isSceneGraphInitialized());
        connect(owner, &QQuickWindow::sceneGraphInvalidated, this, [this]() {
            setParent(nullptr);
            // per request from zccrs.
            // Be Warned: objects may not be expected to be deleted in the rendering thread.
            delete this;
        }, static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::SingleShotConnection));
    }
    virtual ~DataManagerBase() {};
};

template <class T>
class Q_DECL_HIDDEN DataManagerPointer
{
    static_assert(std::is_base_of<DataManagerBase, T>::value);
public:
    DataManagerPointer() noexcept = default;
    constexpr DataManagerPointer(std::nullptr_t) noexcept : DataManagerPointer{} {}
    inline DataManagerPointer(T *p) : pointer(p) {
        if (pointer)
            pointer->ref.ref();
    }

    DataManagerPointer(DataManagerPointer<T> &&other) noexcept
        : pointer(std::exchange(other.pointer, nullptr)) {}

    DataManagerPointer(const DataManagerPointer<T> &other) noexcept
        : pointer(other.pointer) {
        ref();
    }

    DataManagerPointer &operator=(const DataManagerPointer<T> &other) noexcept
    {
        if (this == &other)
            return *this;

        deref();
        pointer = other.pointer;
        ref();
        return *this;
    }

    DataManagerPointer &operator=(DataManagerPointer<T> &&other) noexcept
    {
        if (this == &other)
            return *this;

        deref();
        pointer = std::exchange(other.pointer, nullptr);
        return *this;
    }

    ~DataManagerPointer() {
        deref();
    }

    inline DataManagerPointer<T> &operator=(T* p) {
        if (pointer == p)
            return *this;

        deref();
        pointer = p;
        ref();
        return *this;
    }

    T* data() const noexcept
    { return pointer; }
    T* get() const noexcept
    { return data(); }
    T* operator->() const noexcept
    { return data(); }
    T& operator*() const noexcept
    { return *data(); }
    operator T*() const noexcept
    { return data(); }

    bool isNull() const noexcept
    { return pointer.isNull(); }

    bool operator==(T *other) const noexcept
    { return pointer == other; }
    bool operator!=(T *other) const noexcept
    { return pointer != other; }

private:
    void deref() {
        if (!pointer)
            return;
        if (!pointer->ref.deref()) {
            // Do not let another blitter acquire a manager that is already
            // queued for deletion. The sceneGraphInvalidated hook stays live.
            pointer->setParent(nullptr);
            pointer->DataManagerBase::deleteLater();
            pointer.clear();
        }
    }

    void ref() {
        if (pointer)
            pointer->ref.ref();
    }

    QPointer<T> pointer;
};

template <class Derive, class DataType, typename... DataKeys>
class Q_DECL_HIDDEN DataManager : public DataManagerBase
{
public:
    struct Data {
        int released = 0;
        DataType *data = nullptr;
    };

    static DataManagerPointer<Derive> get(QQuickWindow *owner) {
        return owner->findChild<Derive*>({}, Qt::FindDirectChildrenOnly);
    }

    static DataManagerPointer<Derive> resolveByOwner(const DataManagerPointer<Derive> &other, QQuickWindow *owner) {
        static_assert(QtPrivate::HasQ_OBJECT_Macro<Derive>::Value, "Derive must have Q_OBJECT macro");
        Q_ASSERT(owner);
        if (other && other->owner() == owner)
            return other;
        {
            Derive *other = get(owner);
            if (!other)
                other = new Derive(owner);
            return other;
        }
    }

    inline QQuickWindow *owner() const {
        return static_cast<QQuickWindow*>(parent());
    }

    std::weak_ptr<Data> resolve(std::weak_ptr<Data> data, DataKeys&&... keys) {
        struct TryClean {
            TryClean(DataManager *m)
                : manager(m) {}
            ~TryClean() {
                manager->tryClean();
            }
            DataManager *manager;
        };

        [[maybe_unused]] TryClean cleanJob(this);

        {
            auto d = data.lock();
            if (d && dataList.contains(d)) {
                if (get()->check(d->data, std::forward<DataKeys>(keys)...)) {
                    d->released = 0;
                    return data;
                }
                release(data);
            }
        }

        // Another blitter of the same size may still be sampling its image.
        // Only the existing lease above or a released entry can be reused.
        for (const auto &data : std::as_const(dataList)) {
            if (data->released && get()->check(data->data, std::forward<DataKeys>(keys)...)) {
                data->released = 0;
                return data;
            }
        }

        auto newData = std::make_shared<Data>();
        newData->data = get()->create(std::forward<DataKeys>(keys)...);
        if (newData->data) {
            dataList.append(newData);
            return newData;
        }

        return {};
    }

    inline void release(std::weak_ptr<Data> data) {
        auto d = data.lock();
        if (!d)
            return;
        d->released++;
    }

protected:
    struct CleanJob : public QRunnable {
        CleanJob(DataManager *manager)
            : manager(manager) {}

        void run() override {
            if (!manager)
                return;

            manager->cleanJob = nullptr;

            // Collect items to destroy outside the manager's dataList
            // to avoid accessing manager during shared_ptr destruction
            QList<DataType*> itemsToDestroy;
            QList<std::shared_ptr<Data>> tmp;
            tmp.swap(manager->dataList);
            manager->dataList.reserve(tmp.size());

            for (const auto &data : std::as_const(tmp)) {
                if (data->released > 2) {
                    // Collect items to destroy instead of destroying immediately
                    itemsToDestroy.append(data->data);
                } else {
                    manager->dataList << data;

                    if (data->released > 0)
                        ++data->released;
                }
            }

            // Destroy items after we're done accessing manager
            // This prevents crashes from shared_ptr destruction during dataList iteration
            for (auto item : std::as_const(itemsToDestroy)) {
                manager->get()->destroy(item);
            }
        }

        QPointer<DataManager> manager;
    };

    inline void tryClean() {
        if (Q_LIKELY(!cleanJob)) {
            cleanJob = new CleanJob(this);
            owner()->scheduleRenderJob(cleanJob, QQuickWindow::AfterRenderingStage);
        }
    }

    inline const Derive *get() const {
        return static_cast<const Derive*>(this);
    }

    inline Derive *get() {
        return static_cast<Derive*>(this);
    }

    using QObject::deleteLater;
    ~DataManager() override {
        for (auto data : std::as_const(dataList)) {
            Derive::destroy(data->data);
        }
    }

private:
    friend Derive;

    DataManager(QQuickWindow *owner)
        : DataManagerBase(owner) {
        Q_ASSERT(owner->findChildren<Derive*>(Qt::FindDirectChildrenOnly).size() == 0);
    }

protected:

    QList<std::shared_ptr<Data>> dataList;
    QRunnable *cleanJob = nullptr;
};

// Private QRhi images, not DMA-BUF imports. Their lifetime and compatibility
// depend only on the Vulkan renderer and the texture description.
class Q_DECL_HIDDEN VulkanTextureManager
    : public DataManager<VulkanTextureManager, QRhiTexture, QRhiTexture::Format,
                         const QSize &, QRhiTexture::Flags>
{
    Q_OBJECT
    friend class DataManager;

    explicit VulkanTextureManager(QQuickWindow *owner)
        : DataManager(owner) {
        Q_ASSERT(owner->rhi()->backend() == QRhi::Vulkan);
    }

    static bool check(QRhiTexture *texture, QRhiTexture::Format format,
                      const QSize &size, QRhiTexture::Flags flags) {
        return texture->format() == format && texture->pixelSize() == size
            && texture->flags() == (QRhiTexture::RenderTarget | flags);
    }

    QRhiTexture *create(QRhiTexture::Format format, const QSize &size, QRhiTexture::Flags flags) {
        auto texture = owner()->rhi()->newTexture(format, size, 1,
                                                  QRhiTexture::RenderTarget | flags);
        texture->setName(QByteArrayLiteral("WaylibRenderBufferNodeTexture"));
        if (!texture->create()) {
            qCWarning(lcWlRenderBuffer) << "Failed to create QRhi texture for WRenderBufferNode"
                                        << "format" << format
                                        << "size" << size;
            delete texture;
            return nullptr;
        }

        return texture;
    }

    static void destroy(QRhiTexture *texture) { delete texture; }
};

// GLES blits run on a separate offscreen QRhi. Never begin an offscreen
// frame on the compositor's QRhi while it is recording its own frame.
class Q_DECL_HIDDEN GlesRenderer
    : public DataManager<GlesRenderer, QRhiTexture, QRhiTexture::Format,
                         const QSize &, QRhiTexture::Flags>
{
    Q_OBJECT
public:
    bool isValid() const { return renderer && rhi(); }

    QRhi *rhi() const {
        return m_rhi ? m_rhi->rhi : nullptr;
    }

    QQuickGraphicsConfiguration graphicsConfiguration() const {
        return m_rhi->gc;
    }

    void sync(const QSize &pixelSize, QSGRootNode *rootNode,
              const QMatrix4x4 &matrix = {}, const QMatrix4x4 &baseProjectionMatrix = {},
              QSGRenderer *base = nullptr, const QVector2D &dpr = {}) {
        Q_ASSERT(!renderer->rootNode());

        if (base) {
            renderer->setDevicePixelRatio(base->devicePixelRatio());
            renderer->setDeviceRect(base->deviceRect());
            renderer->setViewportRect(base->viewportRect());

            renderer->setProjectionMatrix(baseProjectionMatrix);
            renderer->setProjectionMatrixWithNativeNDC(base->projectionMatrixWithNativeNDC(0));
        } else {
            renderer->setDevicePixelRatio(1.0);
            renderer->setDeviceRect(QRect(QPoint(0, 0), pixelSize));
            renderer->setViewportRect(pixelSize);

            QRectF rect(QPointF(0, 0), QSizeF(pixelSize.width() / dpr.x(),
                                              pixelSize.height() / dpr.y()));
            renderer->setProjectionMatrixToRect(rect, rhi()->isYUpInNDC()
                                                          ? QSGRenderer::MatrixTransformFlipY
                                                          : QSGRenderer::MatrixTransformFlag {});
        }

        if (Q_UNLIKELY(!matrix.isIdentity())) {
            renderer->setProjectionMatrix(renderer->projectionMatrix(0) * matrix);
            renderer->setProjectionMatrixWithNativeNDC(renderer->projectionMatrixWithNativeNDC(0) * matrix);
        }

        renderer->setRootNode(rootNode);
    }

    bool preprocess(QRhiRenderTarget *rt, qreal &oldDPR, QRhiCommandBuffer* &oldCB,
                    const QVector<QRect> &nestedScissors = {}) {
        if (m_batchRenderer)
            m_batchRenderer->setNestedScissors(nestedScissors);
        QRhiCommandBuffer *cb = nullptr;
        if (rhi()->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess) {
            if (m_batchRenderer)
                m_batchRenderer->setNestedScissors({});
            return false;
        }
        Q_ASSERT(cb);

        renderer->setRenderTarget({ rt, rt->renderPassDescriptor(), cb });
        auto dc = static_cast<QSGDefaultRenderContext*>(context);
        oldDPR = dc->currentDevicePixelRatio();
        oldCB = dc->currentFrameCommandBuffer();
        context->prepareSync(renderer->devicePixelRatio(), cb, graphicsConfiguration());

        W_PRIVATE_BF_SET(*renderer, QSGRenderer_m_nodes_dont_preprocess_tag, k_m_is_rendering_bit, true);
        rendererPreprocess(renderer);

        return true;
    }

    bool render(qreal oldDPR, QRhiCommandBuffer* &oldCB) {
        Q_ASSERT(W_PRIVATE_BF_GET(*renderer, QSGRenderer_m_nodes_dont_preprocess_tag, k_m_is_rendering_bit));
        rendererRender(renderer);
        W_PRIVATE_BF_SET(*renderer, QSGRenderer_m_nodes_dont_preprocess_tag, k_m_is_rendering_bit, false);
        W_PRIVATE_BF_SET(*renderer, QSGRenderer_m_nodes_dont_preprocess_tag, k_m_changed_emitted_bit, false);

        context->prepareSync(oldDPR, oldCB, graphicsConfiguration());
        return rhi()->endOffscreenFrame() == QRhi::FrameOpSuccess;
    }

    bool render(QRhiRenderTarget *rt, WSGBatchRenderer::PassStatus *frame,
                const QSGClipNode *clip = nullptr, const QVector<QRect> &nestedScissors = {}) {
        auto *batch = dynamic_cast<WSGBatchRenderer::Renderer *>(renderer);
        if (batch)
            batch->setInlineState(clip, frame);
        const auto guard = qScopeGuard([&] {
            if (batch) {
                batch->setInlineState(nullptr, nullptr);
                batch->setNestedScissors({});
            }
            renderer->setRootNode(nullptr);
        });
        qreal oldDPR;
        QRhiCommandBuffer *oldCB;

        if (!preprocess(rt, oldDPR, oldCB, nestedScissors))
            return false;

        return render(oldDPR, oldCB) && (!frame || frame->valid);
    }

private:
    friend class DataManager;

    GlesRenderer(QQuickWindow *owner)
        : DataManager(owner) {
        Q_ASSERT(owner->findChildren<GlesRenderer*>(Qt::FindDirectChildrenOnly).size() == 1);
        Q_ASSERT(owner->rhi()->backend() == QRhi::OpenGLES2);
        std::unique_ptr<QOffscreenSurface> fallbackSurface(new QW::OffscreenSurface(nullptr));
        fallbackSurface->create();

        auto rhi = QSGRhiSupport::instance()->createRhi(owner, fallbackSurface.get());
        if (!rhi.rhi)
            return;
        Q_ASSERT(rhi.rhi->backend() == owner->rhi()->backend());
        m_rhi.reset(new Rhi());
        m_rhi->rhi = rhi.rhi;
        m_rhi->own = rhi.own;
        m_rhi->gc = owner->graphicsConfiguration();
        m_rhi->offscreenSurface = fallbackSurface.release();

        context = QQuickWindowPrivate::get(owner)->context;
        // Both the effect and the canvas use painter order.
        renderer = context->createRenderer(QSGRendererInterface::RenderMode2DNoDepthBuffer);
        m_batchRenderer = dynamic_cast<WSGBatchRenderer::Renderer *>(renderer);
        if (renderer)
            renderer->setClearColor(Qt::transparent);
    }

    ~GlesRenderer() override {
        delete renderer;
    }

    static bool check(QRhiTexture *texture, QRhiTexture::Format format,
                      const QSize &size, QRhiTexture::Flags flags) {
        return texture->pixelSize() == size && texture->format() == format
            && texture->flags() == (QRhiTexture::RenderTarget | flags);
    }

    QRhiTexture *create(QRhiTexture::Format format, const QSize &size, QRhiTexture::Flags flags) {
        // Both QRhis use the window's GL context. This image never leaves GL:
        // let the driver choose storage for its actual extent. A scanout
        // modifier that works at 2560x1440 can fail for a 3200x63 backdrop.
        std::unique_ptr<QRhiTexture> texture(
            owner()->rhi()->newTexture(format, size, 1, QRhiTexture::RenderTarget | flags));
        texture->setName(QByteArrayLiteral("WaylibGlesBackdrop"));
        return texture->create() ? texture.release() : nullptr;
    }

    static void destroy(QRhiTexture *texture) { delete texture; }

    struct Rhi {
        QRhi *rhi = nullptr;
        QOffscreenSurface *offscreenSurface = nullptr;
        bool own = false;
        QQuickGraphicsConfiguration gc;

        ~Rhi() {
            if (own) {
                if (auto *rhiSupport = QSGRhiSupport::instance())
                    rhiSupport->destroyRhi(rhi, gc);
                else
                    delete rhi;
            }

            delete offscreenSurface;
        }
    };

    QSGRenderContext *context = nullptr;
    QSGRenderer *renderer = nullptr;
    WSGBatchRenderer::Renderer *m_batchRenderer = nullptr;
    QScopedPointer<Rhi> m_rhi;
};

// A QSG batch renderer owns its Elements and their shader-resource bindings.
// Reusing one renderer for multiple blitter roots in the same Vulkan command
// buffer lets Qt recycle and update a descriptor set that an earlier root has
// already bound. Keep one renderer per blitter role instead. Qt's render
// context still shares shader and pipeline caches between these renderers.
class Q_DECL_HIDDEN VulkanInlineRenderer
{
public:
    VulkanInlineRenderer(QQuickWindow *owner, const void *blitterNode,
                         const char *role)
        : m_owner(owner)
        , m_blitterNode(blitterNode)
        , m_role(role)
    {
        if (!owner || !owner->rhi()
            || owner->rhi()->backend() != QRhi::Vulkan) {
            return;
        }

        m_rhi = owner->rhi();
        m_graphicsConfiguration = owner->graphicsConfiguration();
        m_context = QQuickWindowPrivate::get(owner)->context;
        if (!m_context)
            return;

        // The surrounding compositor owns the shared depth attachment.
        m_renderer = m_context->createRenderer(
            QSGRendererInterface::RenderMode2DNoDepthBuffer);

        if (m_renderer && WVulkanTrace::enabled()) {
            qCDebug(lcWlRenderBuffer).noquote()
                << QStringLiteral("VKTRACE event=blitter-inline-renderer-create node=%1 role=%2 renderer=%3")
                       .arg(quintptr(m_blitterNode), 0, 16)
                       .arg(QString::fromLatin1(m_role))
                       .arg(quintptr(m_renderer), 0, 16);
        }
    }

    ~VulkanInlineRenderer()
    {
        if (!m_renderer)
            return;

        Q_ASSERT(!m_prepared);
        m_renderer->setRootNode(nullptr);
        if (WVulkanTrace::enabled()) {
            qCDebug(lcWlRenderBuffer).noquote()
                << QStringLiteral("VKTRACE event=blitter-inline-renderer-destroy node=%1 role=%2 renderer=%3")
                       .arg(quintptr(m_blitterNode), 0, 16)
                       .arg(QString::fromLatin1(m_role))
                       .arg(quintptr(m_renderer), 0, 16);
        }
        delete m_renderer;
    }

    bool isValid() const
    {
        return m_renderer && m_rhi && m_context;
    }

    QQuickWindow *owner() const
    {
        return m_owner;
    }

    QSGRenderer *renderer() const
    {
        return m_renderer;
    }

    QSGRootNode *rootNode() const
    {
        return m_renderer ? m_renderer->rootNode() : nullptr;
    }

    bool sync(const QSize &pixelSize, QSGRootNode *rootNode,
              const QMatrix4x4 &matrix = {},
              const QMatrix4x4 &baseProjectionMatrix = {},
              QSGRenderer *base = nullptr, const QVector2D &dpr = {})
    {
        if (!isValid() || !rootNode || m_prepared)
            return false;

        if (base) {
            m_renderer->setDevicePixelRatio(base->devicePixelRatio());
            m_renderer->setDeviceRect(base->deviceRect());
            m_renderer->setViewportRect(base->viewportRect());
            m_renderer->setProjectionMatrix(baseProjectionMatrix);
            m_renderer->setProjectionMatrixWithNativeNDC(
                base->projectionMatrixWithNativeNDC(0));
        } else {
            if (dpr.x() <= 0.0f || dpr.y() <= 0.0f)
                return false;

            m_renderer->setDevicePixelRatio(1.0);
            m_renderer->setDeviceRect(QRect(QPoint(0, 0), pixelSize));
            m_renderer->setViewportRect(pixelSize);
            const QRectF rect(
                QPointF(0, 0),
                QSizeF(pixelSize.width() / dpr.x(),
                       pixelSize.height() / dpr.y()));
            // The backdrop is exposed as an ordinary, unmirrored QSGTexture.
            // Match QQuickWindow's projection for a redirected render target
            // so Vulkan's Y-down NDC does not turn the rotated copy upside down.
            m_renderer->setProjectionMatrixToRect(
                rect,
                !m_rhi->isYUpInNDC()
                    ? QSGRenderer::MatrixTransformFlipY
                    : QSGRenderer::MatrixTransformFlag {});
        }

        if (Q_UNLIKELY(!matrix.isIdentity())) {
            m_renderer->setProjectionMatrix(
                m_renderer->projectionMatrix(0) * matrix);
            m_renderer->setProjectionMatrixWithNativeNDC(
                m_renderer->projectionMatrixWithNativeNDC(0) * matrix);
        }

        auto *oldRoot = m_renderer->rootNode();
        m_renderer->setRootNode(rootNode);
        if (oldRoot != rootNode && WVulkanTrace::enabled()) {
            qCDebug(lcWlRenderBuffer).noquote()
                << QStringLiteral("VKTRACE event=blitter-inline-renderer-root node=%1 role=%2 renderer=%3 old=%4 new=%5")
                       .arg(quintptr(m_blitterNode), 0, 16)
                       .arg(QString::fromLatin1(m_role))
                       .arg(quintptr(m_renderer), 0, 16)
                       .arg(quintptr(oldRoot), 0, 16)
                       .arg(quintptr(rootNode), 0, 16);
        }
        return true;
    }

    bool prepareInline(QRhiRenderTarget *renderTarget,
                       QRhiCommandBuffer *commandBuffer,
                       WSGBatchRenderer::PassStatus *owner,
                       const QSGClipNode *inheritedClip = nullptr,
                       const QVector<QRect> &scissors = {})
    {
        if (!isValid() || !rootNode() || !renderTarget || !commandBuffer
            || m_prepared) {
            return false;
        }

        // The inline updater rebuilds every node's clipList. Seed its stack
        // with the outer chain in scene coordinates, rather than splicing it
        // onto a temporary clip that updateStates() immediately overwrites.
        if (inheritedClip || owner) {
            auto *batch = dynamic_cast<WSGBatchRenderer::Renderer *>(m_renderer);
            if (!batch)
                return false;
            batch->setInlineState(inheritedClip, owner);
            batch->setNestedScissors(scissors);
        }
        m_renderer->setRenderTarget(
            {renderTarget, renderTarget->renderPassDescriptor(), commandBuffer});
        auto *defaultContext = static_cast<QSGDefaultRenderContext *>(m_context);
        m_oldDpr = defaultContext->currentDevicePixelRatio();
        m_oldCommandBuffer = defaultContext->currentFrameCommandBuffer();
        m_context->prepareSync(m_renderer->devicePixelRatio(), commandBuffer,
                               m_graphicsConfiguration);

        // These public Qt stages deliberately split resource preparation from
        // draw recording so the caller can begin the compatible render pass in
        // between. They also maintain QSGRenderer's private state themselves.
        m_renderer->prepareSceneInline();
        m_prepared = true;
        return true;
    }

    void renderInline()
    {
        Q_ASSERT(m_renderer && m_prepared);
        m_renderer->renderSceneInline();
        if (auto *batch = dynamic_cast<WSGBatchRenderer::Renderer *>(m_renderer)) {
            batch->setInlineState(nullptr, nullptr);
            batch->setNestedScissors({});
        }
        m_context->prepareSync(m_oldDpr, m_oldCommandBuffer,
                               m_graphicsConfiguration);
        m_oldCommandBuffer = nullptr;
        m_prepared = false;
    }

    void detachRoot()
    {
        if (!m_renderer)
            return;
        Q_ASSERT(!m_prepared);
        m_renderer->setRootNode(nullptr);
    }

private:
    QQuickWindow *m_owner = nullptr;
    const void *m_blitterNode = nullptr;
    const char *m_role = nullptr;
    QRhi *m_rhi = nullptr;
    QSGRenderContext *m_context = nullptr;
    QSGRenderer *m_renderer = nullptr;
    QQuickGraphicsConfiguration m_graphicsConfiguration;
    qreal m_oldDpr = 1.0;
    QRhiCommandBuffer *m_oldCommandBuffer = nullptr;
    bool m_prepared = false;
};

static QSizeF mapSize(const QRectF &source, const QMatrix4x4 &matrix)
{
    auto topLeft = matrix.map(source.topLeft());
    auto bottomLeft = matrix.map(source.bottomLeft());
    auto topRight = matrix.map(source.topRight());
    auto bottomRight = matrix.map(source.bottomRight());

    const qreal width1 = std::sqrt(std::pow(topRight.x() - topLeft.x(), 2)
                                   + std::pow(topRight.y() - topLeft.y(), 2));
    const qreal width2 = std::sqrt(std::pow(bottomRight.x() - bottomLeft.x(), 2)
                                   + std::pow(bottomRight.y() - bottomLeft.y(), 2));
    const qreal height1 = std::sqrt(std::pow(bottomLeft.x() - topLeft.x(), 2)
                                    + std::pow(bottomLeft.y() - topLeft.y(), 2));
    const qreal height2 = std::sqrt(std::pow(bottomRight.x() - topRight.x(), 2)
                                    + std::pow(bottomRight.y() - topRight.y(), 2));

    QSizeF size;
    size.setWidth(std::max(width1, width2));
    size.setHeight(std::max(height1, height2));

    return size;
}

// Geometry only. A half-turn can be stored as a negative scale by
// QMatrix4x4::optimize(), so rotation flags alone cannot select a raw copy.
// The offscreen quad is specified in canvas pixels; its projection maps
// these back onto the blitter's local plane (including viewport offsets).
struct BackdropGeometry
{
    QRect copy;
    QSize size;
    bool resample = false;
    QMatrix4x4 canvasToLocal;
    QVector2D density;

    static BackdropGeometry from(const QRectF &rect, const QMatrix4x4 &matrix,
                                 const QTransform &pixels, QSize canvas, int limit)
    {
        if (rect.isEmpty())
            return {};
        const auto localToCanvas = matrix.toTransform() * pixels;
        bool invertible;
        const auto inverse = localToCanvas.inverted(&invertible);
        if (!invertible)
            return {};
        BackdropGeometry result;
        QSizeF extent;
        if (matrix.isAffine() && !matrix(0, 1) && !matrix(1, 0)
            && matrix(0, 0) > 0 && matrix(1, 1) > 0) {
            const auto map = WSGBatchRenderer::BackdropMap::from(
                pixels.mapRect(matrix.mapRect(rect)), canvas);
            result.copy = map.copy;
            result.resample = map.resample;
            extent = map.sample.size();
        } else {
            // Projective or reversed axes: keep the complete input accessible.
            result.copy = QRect(QPoint(), canvas);
            result.resample = true;
            extent = mapSize(rect, QMatrix4x4(localToCanvas));
        }
        if (result.copy.isEmpty() || !(extent.width() > 0 && extent.width() <= limit
                                       && extent.height() > 0 && extent.height() <= limit))
            return {};
        result.size = QSize(qCeil(extent.width()), qCeil(extent.height()));
        result.canvasToLocal = QMatrix4x4(inverse);
        result.density = QVector2D(result.size.width() / rect.width(), result.size.height() / rect.height());
        return result;
    }
};

inline static void restoreChildNodesTo(QSGNode *node, QSGNode *realParent) {
    Q_ASSERT(realParent->firstChild() == node->firstChild());
    Q_ASSERT(realParent->lastChild() == node->lastChild());

    WQmlHelper::QSGNode_subtreeRenderableCount(node) = 0;
    WQmlHelper::QSGNode_firstChild(node) = nullptr;
    WQmlHelper::QSGNode_lastChild(node) = nullptr;

    node = realParent->firstChild();
    do {
        WQmlHelper::QSGNode_parent(node) = realParent;
        node = node->nextSibling();
    } while (node);
}

inline static void overrideChildNodesTo(QSGNode *node, QSGNode *newParent) {
    Q_ASSERT(newParent->childCount() == 0);
    Q_ASSERT(node->firstChild());
    WQmlHelper::QSGNode_subtreeRenderableCount(newParent) = 0;
    WQmlHelper::QSGNode_firstChild(newParent) = node->firstChild();
    WQmlHelper::QSGNode_lastChild(newParent) = node->lastChild();

    node = newParent->firstChild();
    do {
        WQmlHelper::QSGNode_parent(node) = newParent;
        node->markDirty(QSGNode::DirtyNodeAdded);
        node = node->nextSibling();
    } while (node);
}

namespace {

bool propertyReferencesItem(const QQuickItem *item, const char *name,
                            const QQuickItem *target)
{
    return item->property(name).value<QQuickItem *>() == target;
}

bool hasItemLayer(const QQuickItem *item)
{
    const auto *d = QQuickItemPrivate::get(item);
    return d->extra.isAllocated() && d->extra->layer
        && d->extra->layer->enabled();
}

// True when every draw of \a item (and therefore every texture read it
// performs) is recorded in an offscreen layer pass rather than in the canvas
// pass. A layered item and anything below it satisfies this; so does an item
// that is wrapped by a hiding ShaderEffectSource (hideSource makes the item's
// own opacity node block the canvas-pass draw, and the grab pass samples it
// offscreen), and layer.effect(), which renders the item into a
// ShaderEffectSource first.
bool isRenderedOffscreen(const QQuickItem *item, const QQuickItem *container,
                         const QVarLengthArray<QQuickItem *, 8> &hidingSources)
{
    for (auto *ancestor = const_cast<QQuickItem *>(item);
         ancestor && ancestor != container;
         ancestor = ancestor->parentItem()) {
        if (hasItemLayer(ancestor))
            return true;
        const auto *d = QQuickItemPrivate::get(ancestor);
        if (d->extra.isAllocated() && d->extra->layer
            && d->extra->layer->effectSource()) {
            return true;
        }

        for (auto *source : hidingSources) {
            if (source->property("sourceItem").value<QQuickItem *>()
                == ancestor) {
                return true;
            }
        }
    }
    return false;
}

struct DirectDownstreamInfo {
    int consumerCount = 0;
    QQuickItem *firstConsumer = nullptr;
    const char *reason = "no-consumer";
};

// Collect every item below the blitter container that samples the canvas
// texture provider. Direct sampling is only safe while all of those samples
// happen outside the canvas render pass: sampling an image that is still an
// active color attachment is a Vulkan feedback loop.
DirectDownstreamInfo analyzeDirectDownstream(QQuickItem *container,
                                             QQuickItem *content)
{
    DirectDownstreamInfo info;
    if (!container || !content)
        return info;

    QVector<QQuickItem *> items;
    QVarLengthArray<QQuickItem *, 8> hidingSources;
    QVarLengthArray<QQuickItem *, 64> pending;
    pending.append(container);
    while (!pending.isEmpty()) {
        auto *item = pending.last();
        pending.removeLast();
        if (!item)
            continue;
        items.append(item);

        if (item->inherits("QQuickShaderEffectSource")) {
            if (propertyReferencesItem(item, "sourceItem", content)) {
                // MultiEffect's QGfxSourceProxy only creates a
                // ShaderEffectSource when its input is not a texture
                // provider. Grabbing the canvas through an image node would
                // bypass this texture and its subrect.
                info.reason = "canvas-grabbed-by-shader-effect-source";
                return info;
            }
            if (item->property("hideSource").toBool())
                hidingSources.append(item);
        }

        const auto &children = QQuickItemPrivate::get(item)->childItems;
        for (auto *child : children)
            pending.append(child);
    }

    for (auto *item : std::as_const(items)) {
        if (item->inherits("QQuickMultiEffect")
            && item->property("hasProxySource").toBool()) {
            info.reason = "multi-effect-proxy-source";
            return info;
        }

        // Only nodes that actually sample a texture count. Plain items can
        // forward the blitter canvas through a custom `source` property (for
        // example the GlassEffect root item); they do not read it themselves.
        const bool isSampler = item->inherits("QQuickShaderEffect")
            || item->inherits("QQuickMultiEffect");
        const bool samplesCanvas =
            (isSampler
                && (propertyReferencesItem(item, "source", content)
                    || propertyReferencesItem(item, "src", content)))
            || (item->inherits("QQuickShape")
                && propertyReferencesItem(item, "fillItem", content));
        if (!samplesCanvas)
            continue;

        if (!info.firstConsumer)
            info.firstConsumer = item;
        ++info.consumerCount;
        if (!isRenderedOffscreen(item, container, hidingSources)) {
            qCDebug(lcWlRenderBuffer)
                << "Direct backdrop rejected: canvas consumer draws in the canvas pass"
                << "item" << item
                << "class" << item->metaObject()->className()
                << "parent" << item->parentItem()
                << "parentClass"
                << (item->parentItem()
                        ? item->parentItem()->metaObject()->className()
                        : "");
            info.reason = "canvas-sampled-in-canvas-pass";
            return info;
        }
    }

    if (!info.consumerCount)
        return info;

    info.reason = nullptr;
    return info;
}

} // namespace


namespace {

template <typename T>
void releaseRhiResourceLater(T *&resource)
{
    if (!resource)
        return;
    resource->deleteLater();
    resource = nullptr;
}

void releaseRhiRenderTargetLater(QRhiTextureRenderTarget *&target)
{
    if (!target)
        return;
    QRhiRenderPassDescriptor *rp = target->renderPassDescriptor();
    target->setRenderPassDescriptor(nullptr);
    releaseRhiResourceLater(rp);
    target->deleteLater();
    target = nullptr;
}

struct BackdropBlurDownUniforms
{
    float sourceRect[4];
    float offset[2];
    float pad[2];
};
static_assert(sizeof(BackdropBlurDownUniforms) == 32);

struct BackdropBlurFinalUniforms
{
    float blurWeight1[4];
    float blurWeight2[4];
    float sourceRect[4];
    float maskFrame[4];
    float maskParams[4];
    float colorParams[4];
    float maskRects[64][4];
};
static_assert(sizeof(BackdropBlurFinalUniforms) == 1120);

struct BackdropBlurCompositeUniforms
{
    float mvp[16];
    float params[4];
};
static_assert(sizeof(BackdropBlurCompositeUniforms) == 80);

} // namespace

class Q_DECL_HIDDEN RhiNode : public WRenderBufferNode {
    struct CustomBlurResources {
        QRhi *rhi = nullptr;
        QRhiTexture::Format format = QRhiTexture::UnknownFormat;
        QRhiTexture::Format sourceFormat = QRhiTexture::UnknownFormat;
        bool srgb = false;
        QSize targetSize;
        int levelCount = 0;
        QVector<QSizeF> levelLogicalSizes;
        QVector<QSize> levelSizes;
        QRhiSampler *sampler = nullptr;
        QVector<QRhiTexture *> levelTextures;
        QVector<QRhiTextureRenderTarget *> levelRts;
        QVector<QRhiBuffer *> downUbufs;
        QVector<QRhiShaderResourceBindings *> downSrbs;
        QRhiGraphicsPipeline *downPs = nullptr;
        QRhiTexture *finalTex = nullptr;
        QRhiTextureRenderTarget *finalRt = nullptr;
        QRhiBuffer *finalUbuf = nullptr;
        QRhiShaderResourceBindings *finalSrb = nullptr;
        QRhiGraphicsPipeline *finalPs = nullptr;
        QRhiBuffer *compositeUbuf = nullptr;
        QRhiShaderResourceBindings *compositeSrb = nullptr;
        QRhiGraphicsPipeline *compositePs = nullptr;
        QRhiGraphicsPipeline *compositeStencilPs = nullptr;
        QVector<quint32> outerRpFormat;
        int outerSampleCount = 0;
        QRhiTexture *boundSource = nullptr;
        bool valid = false;
    };

    struct CustomBlurCache {
        bool valid = false;
        QPointer<WBufferRenderer> output;
        quint64 node = 0;
        quint64 sample = 0;
        quint64 scene = 0;
        WVulkanBlurParams params;
        QRect copy;
        QSize size;
    };

public:
    RhiNode(QQuickItem *item)
        : WRenderBufferNode(item, new Texture)
    {

    }

    ~RhiNode() {
        destroy();
    }

    wlr_buffer *debugBuffer() const override {
        auto *texture = sgTexture()->rhiTexture();
        return texture ? WRenderHelper::lookupBuffer(texture) : nullptr;
    }

    void updateCopyInfo(const QPoint &sourcePos, const QRect &copyRect,
                        const QSize &targetSize, const QSize &textureSize, bool reused = false)
    {
        m_copyInfo.sourcePos = sourcePos;
        m_copyInfo.copyRect = copyRect;
        m_copyInfo.targetSize = targetSize;
        m_copyInfo.textureSize = textureSize;
        m_copyInfo.scenePos = m_item ? m_item->mapToScene(QPointF(0, 0)) : QPointF();
        m_copyInfo.itemSize = m_rect.size();
        m_copyInfo.devicePixelRatio = effectiveDevicePixelRatio();
        m_copyInfo.expansion = m_damageExpansion;
        m_copyInfo.reusedSnapshot = reused;
        m_copyInfo.hasContent = contentNode != nullptr;
        m_copyInfo.valid = true;
        // The blur samples the item rect grown by the expansion, in target
        // pixels: this is the region a backdrop change has to repaint whole.
        m_copyInfo.sampleRect = sampleRect;
        m_copyInfo.scissors = { };
        if (auto *bufferRenderer = maybeBufferRenderer()) {
            if (auto *batch = bufferRenderer->batchRenderer())
                m_copyInfo.scissors = batch->damageScissors();
        }
    }

    StateFlags changedStates() const override {
        if (m_item && m_item->window() && m_item->window()->graphicsApi() == QSGRendererInterface::Vulkan)
            return DepthState | StencilState | ScissorState | ColorState | BlendState
                | CullState | ViewportState | RenderTargetState;
        if (contentNode)
            return RenderTargetState | ViewportState | ScissorState | StencilState;
        if (renderData)
            return RenderTargetState | ViewportState | ScissorState;
        return {};
    }

    RenderingFlags flags() const override {
        // Both backends must read the background in painter order. Depth
        // sorting would include opaque foreground in the blur kernel, even
        // when a depth test hides the overdraw on the foreground itself.
        RenderingFlags flags;
        if (m_item && m_item->window() && m_item->window()->graphicsApi() == QSGRendererInterface::Vulkan)
            flags |= NoExternalRendering;
        if (!contentNode || customBlurActive)
            flags |= BoundedRectRendering;
        return flags;
    }

    void releaseResources() override {
        destroy();
    }

    QRhiTexture *currentRenderTexture() const {
        auto rt = renderTarget();
        if (rt->resourceType() != QRhiResource::TextureRenderTarget)
            return nullptr;
        auto rhiRT = static_cast<QRhiTextureRenderTarget*>(rt);
        auto rtDesc = rhiRT->description();
        if (rtDesc.colorAttachmentCount() < 1)
            return nullptr;
        return rtDesc.colorAttachmentAt(0)->texture();
    }

    inline WBufferRenderer *maybeBufferRenderer() const {
        const auto currentRenderer = renderWindow()->currentRenderer();
        if (!currentRenderer || !currentRenderer->renderer())
            return nullptr;
        return renderTarget() == currentRenderer->renderer()->renderTarget().rt
                   ? currentRenderer
                   : nullptr;
    }

    WSGBatchRenderer::PassStatus *canvasFrame() const
    {
        auto *renderer = maybeBufferRenderer();
        auto *batch = renderer ? renderer->batchRenderer() : nullptr;
        return batch ? &batch->passStatus() : nullptr;
    }

    void prepare() override {
        contentNode = nullptr;
        vulkanReady = false;
        glesReady = false;
        customBlurActive = false;
        customBlurPrepared = false;
        sgTexture()->setNormalizedSubRect(QRectF(0, 0, 1, 1));

        if (Q_UNLIKELY(!m_item || !m_item->window())) {
            reset();
            return;
        }

        auto window = renderWindow();
        auto ct = currentRenderTexture();
        if (!ct) {
            reset();
            return;
        }

        if (!WRenderHelper::lookupBuffer(ct)) {
            reset();
            return;
        }

        if (gles && gles->owner() != window)
            destroy();
        if (vulkanTextures && vulkanTextures->owner() != window)
            destroy();

        Q_ASSERT(ct->rhi() == window->rhi());
        const auto currentRenderer = maybeBufferRenderer();
        const QMatrix4x4 matrix = currentRenderer
            ? currentRenderer->currentWorldTransform() * *this->matrix() : *this->matrix();
        const qreal dpr = effectiveDevicePixelRatio();
        const auto pixels = currentRenderer
            ? currentRenderer->inputMapToOutput(currentRenderer->pixelSize()) * QTransform::fromScale(dpr, dpr)
            : QTransform::fromScale(dpr, dpr);
        sampleRect = pixels.mapRect(matrix.mapRect(m_rect.marginsAdded(m_damageExpansion))).toAlignedRect();
        geometry = BackdropGeometry::from(m_rect, matrix, pixels, ct->pixelSize(),
                                          ct->rhi()->resourceLimit(QRhi::TextureSizeMax));
        if (geometry.size.isEmpty()) {
            reset();
            return;
        }
        // A custom Vulkan blur prepares UBOs/SRBs and may issue offscreen
        // passes only when it is actually inside the damage scissors. The
        // batch renderer still calls prepare() for every batch, including
        // blitters culled later; skip those to keep multi-blur partial updates
        // proportional to the affected blurs instead of the total count.
        if (m_vulkanBlurParams.active && !geometry.resample && currentRenderer
            && currentRenderer->batchRenderer()
            && window->rhi()->backend() == QRhi::Vulkan) {
            const auto scissors = currentRenderer->batchRenderer()->damageScissors();
            if (!scissors.isEmpty()) {
                // Use the expanded sample rect so this can only skip nodes
                // that cannot intersect the damage even conservatively.
                QRect sampleNative = sampleRect.adjusted(-1, -1, 1, 1);
                if (!ct->rhi()->isYUpInFramebuffer())
                    sampleNative.moveTop(ct->pixelSize().height() - sampleNative.y()
                                         - sampleNative.height());
                bool intersects = false;
                for (const QRect &r : scissors) {
                    if (r.intersects(sampleNative)) {
                        intersects = true;
                        break;
                    }
                }
                if (!intersects)
                    return;
            }
        }
        if (geometry.resample && !renderData) {
            renderData.reset(new RenderData);
            renderData->imageNode = window->createImageNode();
            renderData->imageNode->setFlag(QSGNode::OwnedByParent);
            renderData->imageNode->setOwnsTexture(false);
            renderData->imageNode->setFiltering(QSGTexture::Linear);
            renderData->texture.setOwnsTexture(false);
            renderData->imageNode->setTexture(&renderData->texture);
            renderData->rootNode.appendChildNode(renderData->imageNode);
        }
        if (m_content) {
            auto rootNode = WQmlHelper::getRootNode(m_content);
            if (rootNode && rootNode->firstChild())
                contentNode = rootNode;
        }
        if (m_vulkanBlurParams.active && window->rhi()->backend() == QRhi::Vulkan) {
            customBlurActive = true;
            contentNode = nullptr;
        }
        if (window->rhi()->backend() == QRhi::OpenGLES2)
            prepareGles(ct);
        else if (window->rhi()->backend() == QRhi::Vulkan)
            prepareVulkan(ct, currentRenderer);
    }

    void prepareVulkan(QRhiTexture *ct, WBufferRenderer *currentRenderer)
    {
        auto *window = renderWindow();
        vulkanResumeTarget = nullptr;
        vulkanDirect = false;
        vulkanRotationDirect = false;
        vulkanDirectSubRect = QRectF(0, 0, 1, 1);
        vulkanDirectConsumer = nullptr;
        vulkanDirectSkipReason = nullptr;
        if (!geometry.resample) {
            vulkanRotationRenderer.reset();
            renderData.reset();
        }
        const bool canCopy = ct->flags().testFlag(QRhiTexture::UsedAsTransferSource);
        const bool canSample = WRenderHelper::canSampleRenderBuffer(ct);
        {
            if (!currentRenderer) {
                setVulkanUnavailable("not rendering through WBufferRenderer", ct);
                return;
            }
            if (!canCopy && !canSample) {
                setVulkanUnavailable("output modifier supports neither transfer-source nor sampled usage", ct);
                return;
            }
            if (ct->sampleCount() != 1) {
                setVulkanUnavailable("multisampled output copy is unsupported", ct);
                return;
            }

            // The resumed pass preserves color only. A shared depth-stencil
            // attachment may be present for clips, but depth sorting must be
            // disabled since depth values would not survive the pass break.
            if (currentRenderer->batchRenderer()
                && currentRenderer->batchRenderer()->usesDepthBuffer()) {
                setVulkanUnavailable("the surrounding renderer uses the depth buffer", ct);
                return;
            }

            auto resumeTarget = currentRenderer->currentVulkanBackdropResumeTarget();
            if (!resumeTarget
                || resumeTarget->resourceType() != QRhiResource::TextureRenderTarget
                || renderTarget()->resourceType() != QRhiResource::TextureRenderTarget) {
                setVulkanUnavailable("Vulkan backdrop resume target is unavailable", ct);
                return;
            }

            auto currentTextureTarget = static_cast<QRhiTextureRenderTarget *>(renderTarget());
            auto resumeTextureTarget = static_cast<QRhiTextureRenderTarget *>(resumeTarget);
            const auto currentDesc = currentTextureTarget->description();
            const auto resumeDesc = resumeTextureTarget->description();
            const bool currentHasDepth = currentDesc.depthTexture()
                || currentDesc.depthStencilBuffer();
            const bool resumeHasDepth = resumeDesc.depthTexture()
                || resumeDesc.depthStencilBuffer();
            if (currentDesc.colorAttachmentCount() < 1
                || resumeDesc.colorAttachmentCount() < 1
                || currentDesc.colorAttachmentAt(0)->texture() != ct
                || resumeDesc.colorAttachmentAt(0)->texture() != ct
                // The current and resumed targets must agree on the depth
                // attachment: both are created together from the same
                // withDepthStencil decision. A mismatch would make the resumed
                // pass incompatible with the pipelines created for the
                // current target.
                || currentHasDepth != resumeHasDepth
                || !resumeTextureTarget->flags().testFlag(
                    QRhiTextureRenderTarget::PreserveColorContents)) {
                setVulkanUnavailable("Vulkan backdrop target attachments are incompatible", ct);
                return;
            }
            vulkanResumeTarget = resumeTextureTarget;
        }

        const auto &pixelSize = geometry.size;
        const auto &vulkanCopySourceRect = geometry.copy;
        const bool hasRotation = geometry.resample;
        {
            const QRect renderTargetRect(QPoint(0, 0), ct->pixelSize());

            // Direct sampling hands the canvas QRhiTexture to the effect
            // instead of copying the item region into a backdrop texture. It
            // is only equivalent while the blitter covers the entire canvas:
            // a partial region would have to be expressed through
            // QSGTexture::normalizedTextureSubRect(), and Qt Quick's
            // MultiEffect does not honor it (its main shader binds several
            // samplers, so Qt's single-sampler atlas-texture path cannot
            // shift the geometry, and its shaders have no qt_SubRect_
            // uniforms). Such blitters keep the copy path.
            if (customBlurActive) {
                // The built-in blur shader samples an arbitrary normalized
                // canvas subrect, so it does not have MultiEffect's
                // full-canvas-only limitation. A plain canvas source avoids
                // the intermediate copy entirely.
                if (hasRotation) {
                    vulkanDirectSkipReason = "rotated";
                } else if (!WRenderHelper::vulkanDirectBackdropEnabled()) {
                    vulkanDirectSkipReason = "disabled-by-environment";
                } else if (!canSample) {
                    vulkanDirectSkipReason = "canvas-is-not-sampleable";
                } else {
                    vulkanDirect = true;
                    const QSize canvasSize = ct->pixelSize();
                    vulkanDirectSubRect = QRectF(
                        qreal(vulkanCopySourceRect.x()) / canvasSize.width(),
                        qreal(vulkanCopySourceRect.y()) / canvasSize.height(),
                        qreal(vulkanCopySourceRect.width()) / canvasSize.width(),
                        qreal(vulkanCopySourceRect.height()) / canvasSize.height());
                }
            } else if (hasRotation) {
                vulkanDirectSkipReason = "rotated";
            } else if (!WRenderHelper::vulkanDirectBackdropEnabled()) {
                vulkanDirectSkipReason = "disabled-by-environment";
            } else if (vulkanCopySourceRect != renderTargetRect) {
                vulkanDirectSkipReason = "partial-canvas-subrect";
            } else {
                if (!canSample) {
                    vulkanDirectSkipReason = "canvas-is-not-sampleable";
                } else {
                    auto *blitter = qobject_cast<WRenderBufferBlitter *>(
                        m_item.data());
                    const DirectDownstreamInfo downstream =
                        analyzeDirectDownstream(m_content,
                                                blitter ? blitter->content()
                                                        : nullptr);
                    if (downstream.reason) {
                        vulkanDirectSkipReason = downstream.reason;
                    } else {
                        vulkanDirect = true;
                        vulkanDirectSubRect = QRectF(0, 0, 1, 1);
                        vulkanDirectConsumer = downstream.firstConsumer;
                    }
                }
            }

            if (hasRotation && WRenderHelper::vulkanDirectBackdropEnabled()
                && canSample) {
                // The rotation renderer draws into its own offscreen target,
                // so it can sample the canvas directly instead of copying the
                // whole canvas into a scratch texture first.
                vulkanRotationDirect = true;
            }

            // QRhi's RGB10A2 format maps to VK_FORMAT_A2B10G10R10, while
            // ARGB2101010/XRGB2101010 canvases use A2R10G10B10. vkCmdCopyImage
            // copies raw bits and would swap R/B. Direct sampling keeps the
            // exact format; disable only the copy/rotation scratch path.
            constexpr int kVkFormatA2R10G10B10UnormPack32 = 58;
            const bool exactTenBitCopyMismatch =
                ct->format() == QRhiTexture::RGB10A2
                && WRenderHelper::renderBufferVkFormat(ct)
                    == kVkFormatA2R10G10B10UnormPack32;
            if (!vulkanDirect && !(hasRotation && vulkanRotationDirect)
                && exactTenBitCopyMismatch) {
                setVulkanUnavailable(
                    "exact A2R10G10B10 backdrop copy is unsupported", ct);
                return;
            }
            if (!vulkanDirect && !(hasRotation && vulkanRotationDirect)
                && !canCopy) {
                // Neither a sampled full-canvas direct path nor a transfer
                // copy is possible. Keep the previous fail-closed behavior
                // instead of attempting an invalid vkCmdCopyImage.
                setVulkanUnavailable(
                    "output modifier cannot copy or directly sample the canvas", ct);
                return;
            }
        }

        if (vulkanDirect) {
            if (vulkanTextures)
                vulkanTextures->release(vulkanTexture);
            vulkanTexture.reset();
            sgTexture()->setTexture(ct);
            sgTexture()->setNormalizedSubRect(vulkanDirectSubRect);
        } else {
            vulkanTextures = VulkanTextureManager::resolveByOwner(vulkanTextures, window);
            vulkanTexture = vulkanTextures->resolve(vulkanTexture, ct->format(), pixelSize,
                                                    ct->flags() & QRhiTexture::sRGB);
            if (Q_UNLIKELY(vulkanTexture.expired())) {
                failVulkanPreparation("failed to allocate the backdrop texture", ct);
                return;
            }
        }

        if (renderData) {
            auto *target = vulkanTexture.lock()->data;
            if (!renderData->rt || renderData->rt->description().colorAttachmentAt(0)->texture() != target) {
                auto *newRT = ct->rhi()->newTextureRenderTarget(QRhiTextureRenderTargetDescription(target));
                // Qt's pipeline key omits subpass dependencies. Use the same
                // dependency set as the canvas (VUID-vkCmdDraw-renderPass-02684).
                auto rpDesc = WRenderHelper::newCompatibleRenderPassDescriptor(
                    newRT, QByteArrayLiteral("WaylibRotationRenderTarget"));
                if (!rpDesc) {
                    delete newRT;
                    failVulkanPreparation("failed to build the rotated backdrop render pass", ct);
                    return;
                }
                newRT->setRenderPassDescriptor(rpDesc.release());
                if (!newRT->create()) {
                    delete newRT->renderPassDescriptor();
                    newRT->setRenderPassDescriptor(nullptr);
                    delete newRT;
                    failVulkanPreparation("failed to create rotated backdrop render target", ct);
                    return;
                }

                renderData->rt.reset(newRT);
            }

            if (!vulkanRotationDirect
                && (!renderData->scratchTexture
                    || renderData->scratchTexture->format() != ct->format()
                    || renderData->scratchTexture->pixelSize() != vulkanCopySourceRect.size()
                    || (renderData->scratchTexture->flags() & QRhiTexture::sRGB)
                        != (ct->flags() & QRhiTexture::sRGB))) {
                const QRhiTexture::Flags scratchFlags = ct->flags() & QRhiTexture::sRGB;
                std::unique_ptr<QRhiTexture> scratchTexture(
                    ct->rhi()->newTexture(ct->format(), vulkanCopySourceRect.size(), 1, scratchFlags));
                scratchTexture->setName(
                    QByteArrayLiteral("WaylibRenderBufferNodeScratchTexture"));
                if (!scratchTexture->create()) {
                    failVulkanPreparation("failed to create rotated backdrop scratch texture", ct);
                    return;
                }
                renderData->scratchTexture = std::move(scratchTexture);
            }
        }

        {
            const auto ensureInlineRenderer = [&] (
                std::unique_ptr<VulkanInlineRenderer> &inlineRenderer,
                const char *role) {
                if (inlineRenderer && inlineRenderer->owner() != window)
                    inlineRenderer.reset();
                if (!inlineRenderer) {
                    inlineRenderer = std::make_unique<VulkanInlineRenderer>(
                        window, this, role);
                }
                return inlineRenderer->isValid();
            };

            if (hasRotation
                && !ensureInlineRenderer(vulkanRotationRenderer, "rotation")) {
                failVulkanPreparation(
                    "failed to create the Vulkan rotation inline renderer", ct);
                return;
            }

            if (!customBlurActive) {
                if (contentNode) {
                    if (!ensureInlineRenderer(vulkanContentRenderer, "content")) {
                        failVulkanPreparation(
                            "failed to create the Vulkan content inline renderer", ct);
                        return;
                    }
                } else {
                    vulkanContentRenderer.reset();
                }
            } else {
                vulkanContentRenderer.reset();
            }
        }

        if (customBlurActive) {
            QRhiTexture *sourceTexture = ct;
            if (!vulkanDirect) {
                const auto entry = vulkanTexture.lock();
                if (!entry) {
                    failVulkanPreparation("failed to lock the backdrop texture", ct);
                    return;
                }
                sourceTexture = entry->data;
            }
            if (!prepareCustomBlur(ct, sourceTexture)) {
                failVulkanPreparation("failed to prepare the Vulkan backdrop blur", ct);
                return;
            }
        }

        vulkanReady = true;
        if (WVulkanTrace::enabled()) {
            const bool outerDepthEnabled = currentRenderer
                && currentRenderer->batchRenderer()
                && currentRenderer->batchRenderer()->usesDepthBuffer();
            qCDebug(lcWlRenderBuffer).noquote()
                << QStringLiteral("VKTRACE event=blitter-prepare node=%1 item=%2 current=%3 resume=%4 color=%5 depth=%6 copyX=%7 copyY=%8 copyW=%9 copyH=%10 dstX=%11 dstY=%12 rotated=%13 content=%14 ordering=%15 depthAware=%16 outerDepth=%17 direct=%18 copy=%19 sampled=%20 consumer=%21 skip=%22")
                       .arg(quintptr(this), 0, 16)
                       .arg(quintptr(m_item.data()), 0, 16)
                       .arg(quintptr(renderTarget()), 0, 16)
                       .arg(quintptr(vulkanResumeTarget), 0, 16)
                       .arg(quintptr(ct), 0, 16)
                       .arg(quintptr(static_cast<QRhiTextureRenderTarget *>(renderTarget())
                                         ->description().depthTexture()), 0, 16)
                       .arg(vulkanCopySourceRect.x())
                       .arg(vulkanCopySourceRect.y())
                       .arg(vulkanCopySourceRect.width())
                       .arg(vulkanCopySourceRect.height())
                       .arg(0)
                       .arg(0)
                       .arg(hasRotation)
                       .arg(bool(contentNode))
                       .arg(QStringLiteral("painter"))
                       .arg(false)
                       .arg(outerDepthEnabled)
                       .arg(vulkanDirect)
                       .arg(!vulkanDirect)
                       .arg(canSample)
                       .arg(quintptr(vulkanDirectConsumer.data()), 0, 16)
                       .arg(vulkanDirectSkipReason
                                ? QString::fromLatin1(vulkanDirectSkipReason)
                                : QStringLiteral("none"));
            if (vulkanDirect) {
                qCDebug(lcWlRenderBuffer).noquote()
                    << QStringLiteral("VKTRACE event=blitter-direct-sample node=%1 canvas=%2 subRectX=%3 subRectY=%4 subRectW=%5 subRectH=%6 consumer=%7")
                           .arg(quintptr(this), 0, 16)
                           .arg(quintptr(ct), 0, 16)
                           .arg(vulkanDirectSubRect.x(), 0, 'f', 6)
                           .arg(vulkanDirectSubRect.y(), 0, 'f', 6)
                           .arg(vulkanDirectSubRect.width(), 0, 'f', 6)
                           .arg(vulkanDirectSubRect.height(), 0, 'f', 6)
                           .arg(quintptr(vulkanDirectConsumer.data()), 0, 16);
            } else if (vulkanDirectSkipReason
                       && vulkanDirectSkipReason != vulkanDirectSkipLogged) {
                qCDebug(lcWlRenderBuffer).noquote()
                    << QStringLiteral("VKTRACE event=blitter-direct-skip node=%1 reason=%2 canvasW=%3 canvasH=%4 copyW=%5 copyH=%6")
                           .arg(quintptr(this), 0, 16)
                           .arg(QString::fromLatin1(vulkanDirectSkipReason))
                           .arg(ct->pixelSize().width())
                           .arg(ct->pixelSize().height())
                           .arg(vulkanCopySourceRect.width())
                           .arg(vulkanCopySourceRect.height());
                vulkanDirectSkipLogged = vulkanDirectSkipReason;
            }
            if (vulkanDirect)
                vulkanDirectSkipLogged = nullptr;
            if (hasRotation) {
                qCDebug(lcWlRenderBuffer).noquote()
                    << QStringLiteral("VKTRACE event=blitter-rotation-geometry node=%1 copyX=%2 copyY=%3 copyW=%4 copyH=%5 targetW=%6 targetH=%7 backdropW=%8 backdropH=%9 dpr=%10")
                           .arg(quintptr(this), 0, 16)
                           .arg(vulkanCopySourceRect.x())
                           .arg(vulkanCopySourceRect.y())
                           .arg(vulkanCopySourceRect.width())
                           .arg(vulkanCopySourceRect.height())
                           .arg(ct->pixelSize().width())
                           .arg(ct->pixelSize().height())
                           .arg(pixelSize.width())
                           .arg(pixelSize.height())
                           .arg(effectiveDevicePixelRatio(), 0, 'f', 3);
            }
        }
    }

    bool hasValidBackdropSnapshot(quint64 nodeId, quint64 sampleRevision,
                                  quint64 sceneRevision) const override
    {
        if (m_vulkanBlurParams.active) {
            if (!customCache.valid || !customCache.output)
                return false;
            if (customCache.node != nodeId || customCache.sample != sampleRevision
                || customCache.scene != sceneRevision) {
                return false;
            }
            auto *window = renderWindow();
            if (!window || window->currentRenderer() != customCache.output)
                return false;
            if (!(customCache.params == m_vulkanBlurParams))
                return false;
            return customCache.copy == geometry.copy && customCache.size == geometry.size;
        }
        if (!cachedSample.output || !sgTexture())
            return false;
        if (cachedSample.revision.node != nodeId
            || cachedSample.revision.sample != sampleRevision
            || cachedSample.revision.scene != sceneRevision) {
            return false;
        }
        // At setDamage() time the previous swapchain target differs from this
        // frame's target, so resolve the owning renderer through the active
        // output instead of comparing QSGRenderNode::renderTarget().
        auto *window = renderWindow();
        if (!window || window->currentRenderer() != cachedSample.output)
            return false;
        auto *texture = sgTexture()->rhiTexture();
        if (!texture || cachedSample.texture != texture->globalResourceId())
            return false;
        return vulkanReady || glesReady;
    }

    void render(const RenderState *state) override {
        customScissorEnabled = state && state->scissorEnabled();
        customScissorRect = state ? state->scissorRect() : QRect();
        customStencilEnabled = state && state->stencilEnabled();
        customStencilValue = state ? state->stencilValue() : 0;
        const auto scissors = WSGBatchRenderer::renderStateScissorRects(state);
        if (vulkanReady && customBlurActive) {
            auto ct = currentRenderTexture();
            if (Q_UNLIKELY(!ct)) {
                disableVulkanForFrame("lost a prepared backdrop attachment", ct);
                return;
            }
            renderVulkanCustomBlur(ct, scissors);
            return;
        }
        if (vulkanReady) {
            const auto texture = vulkanTexture.lock();
            auto ct = currentRenderTexture();
            if (Q_UNLIKELY(!ct || (!vulkanDirect && !texture))) {
                disableVulkanForFrame("lost a prepared backdrop attachment", ct);
                return;
            }
            auto *target = vulkanDirect ? ct : texture->data;
            const auto sample = backdropSample(vulkanDirect ? nullptr : target, ct);
            const bool reuse = canReuseSample(sample, target);
            renderVulkan(ct, target, scissors, reuse);
            rememberSample(sample, ct, reuse, vulkanReady);
            return;
        }
        if (glesReady) {
            const auto texture = glesTexture.lock();
            auto *ct = currentRenderTexture();
            auto *target = texture ? texture->data : nullptr;
            const auto sample = backdropSample(target, ct);
            const bool reuse = canReuseSample(sample, target);
            const bool drawn = texture && renderGles(ct, texture->data, scissors, reuse);
            rememberSample(sample, ct, reuse, drawn);
            if (!drawn)
                failGles("failed to draw the backdrop");
        }
    }

private:
    struct BackdropSample {
        QPointer<WBufferRenderer> output;
        WSGBatchRenderer::Renderer::BackdropRevision revision;
        quint64 texture = 0;
        QMatrix4x4 sceneToBuffer;
        QRect copy;
        bool operator==(const BackdropSample &) const = default;
    };

    BackdropSample backdropSample(QRhiTexture *texture, QRhiTexture *canvas) const
    {
        // The tracker describes the whole untransformed copy only when it
        // isn't clipped or resampled. Direct Vulkan views have no snapshot.
        auto *output = maybeBufferRenderer();
        auto *batch = output ? output->batchRenderer() : nullptr;
        if (!texture || !canvas || !contentNode || !batch || !batch->passStatus().valid
            || geometry.resample || clipList())
            return {};
        QRect sampleScissor = geometry.copy;
        // QRhi scissors use a bottom-left origin, like GLES texture copies.
        if (!canvas->rhi()->isYUpInFramebuffer())
            sampleScissor.moveTop(canvas->pixelSize().height() - sampleScissor.y() - sampleScissor.height());
        const auto revision = batch->backdropRevision(this, sampleScissor);
        if (!revision.node)
            return {};
        return { output, revision, texture->globalResourceId(),
                 output->sceneToBufferTransform(output->pixelSize()), geometry.copy };
    }

    bool canReuseSample(const BackdropSample &sample, QRhiTexture *texture) const
    {
        return sample.output && sample == cachedSample
            && sgTexture()->rhiTexture() == texture
            && !sample.output->batchRenderer()->lastFlushRegion().isFull;
    }

    void rememberSample(const BackdropSample &sample, QRhiTexture *canvas,
                        bool reused, bool drawn)
    {
        const auto *frame = canvasFrame();
        cachedSample = drawn && (!frame || frame->valid) ? sample : BackdropSample{};
        if (canvas && drawn) {
            const QRect copied = reused ? QRect() : geometry.copy;
            updateCopyInfo(copied.topLeft(), copied, canvas->pixelSize(), geometry.size, reused);
        }
    }

    void failGles(const char *reason)
    {
        glesReady = false;
        if (auto *frame = canvasFrame())
            frame->valid = false;
        qCWarning(lcWlRenderBuffer) << "GLES backdrop failed:" << reason << m_item << geometry.size;
    }

    void prepareGles(QRhiTexture *ct)
    {
        gles = GlesRenderer::resolveByOwner(gles, renderWindow());
        if (!gles->isValid()) {
            gles = nullptr;
            failGles("offscreen renderer unavailable");
            return;
        }
        if (!geometry.resample)
            renderData.reset();
        glesTexture = gles->resolve(glesTexture, ct->format(), geometry.size,
                                    ct->flags() & QRhiTexture::sRGB);
        const auto entry = glesTexture.lock();
        if (!entry) {
            reset();
            failGles("texture allocation failed");
            return;
        }
        auto *target = entry->data;
        if (renderData && (!renderData->rt
                || renderData->rt->description().colorAttachmentAt(0)->texture() != target)) {
            // Clear the whole scratch image, including the part that lies
            // outside this output. Only the final canvas pass may preserve.
            auto *rt = gles->rhi()->newTextureRenderTarget(QRhiTextureRenderTargetDescription(target));
            renderData->rt.reset(rt);
            rt->setRenderPassDescriptor(rt->newCompatibleRenderPassDescriptor());
            if (!rt->renderPassDescriptor() || !rt->create()) {
                renderData->rt.reset();
                failGles("offscreen target creation failed");
                return;
            }
        }
        glesReady = true;
    }

    bool renderGles(QRhiTexture *ct, QRhiTexture *target, const QVector<QRect> &scissors, bool reuse)
    {
        if (!ct || !gles)
            return false;
        auto *frame = canvasFrame();
        if (renderData) {
            renderData->texture.setTexture(ct);
            renderData->texture.setTextureSize(ct->pixelSize());
            const QRectF canvas(QPoint(), ct->pixelSize());
            renderData->imageNode->setSourceRect(canvas);
            renderData->imageNode->setRect(canvas);
            gles->sync(geometry.size, &renderData->rootNode, geometry.canvasToLocal, {}, nullptr,
                       geometry.density);
            if (!gles->render(renderData->rt.get(), frame))
                return false;
        } else if (!reuse) {
            auto *rhi = gles->rhi();
            QRhiCommandBuffer *cb = nullptr;
            if (rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess)
                return false;
            auto *rub = rhi->nextResourceUpdateBatch();
            QRhiTextureCopyDescription desc;
            desc.setPixelSize(geometry.copy.size());
            desc.setSourceTopLeft(geometry.copy.topLeft());
            rub->copyTexture(target, ct, desc);
            cb->resourceUpdate(rub);
            if (rhi->endOffscreenFrame() != QRhi::FrameOpSuccess)
                return false;
        }
        if (sgTexture()->rhiTexture() != target)
            sgTexture()->setTexture(target);
        if (!reuse)
            doNotifyTextureChanged();
        if (!contentNode)
            return true;

        auto *rt = static_cast<QRhiTextureRenderTarget *>(renderTarget());
        const auto saved = rt->flags();
        // The offscreen renderer builds its own clip chain starting at
        // reference one. Never load the canvas renderer's stencil values.
        rt->setFlags((saved | QRhiTextureRenderTarget::PreserveColorContents)
                     & ~QRhiTextureRenderTarget::PreserveDepthStencilContents);
        const auto restore = qScopeGuard([&] { rt->setFlags(saved); });
        auto *outer = maybeBufferRenderer();
        auto *base = outer ? outer->renderer() : nullptr;
        if (!clipList() && inheritedOpacity() == 1.0) {
            gles->sync(ct->pixelSize(), contentNode, *matrix(), *projectionMatrix(), base);
            return gles->render(rt, frame, nullptr, scissors);
        }
        if (!node)
            node.reset(new Node);
        node->opacityNode.setOpacity(inheritedOpacity());
        node->transformNode.setMatrix(*matrix());
        overrideChildNodesTo(contentNode, &node->opacityNode);
        const auto detach = qScopeGuard([&] { restoreChildNodesTo(&node->opacityNode, contentNode); });
        gles->sync(ct->pixelSize(), &node->rootNode, {}, *projectionMatrix(), base);
        return gles->render(rt, frame, clipList(), scissors);
    }

    void logVulkanUnavailable(const char *reason, QRhiTexture *renderTexture) {
        if (vulkanUnavailableLogged)
            return;

        qCWarning(lcWlRenderBuffer) << "Disabled RenderBufferBlitter for Vulkan render target"
                                    << "reason" << reason
                                    << "item" << m_item
                                    << "itemSize" << m_size
                                    << "renderTargetSize"
                                    << (renderTexture ? renderTexture->pixelSize() : QSize());
        vulkanUnavailableLogged = true;
    }

    // Unsupported canvas: retain the existing no-backdrop fallback.
    void setVulkanUnavailable(const char *reason, QRhiTexture *renderTexture) {
        vulkanReady = false;
        vulkanResumeTarget = nullptr;
        const bool hadTexture = sgTexture()->rhiTexture();
        reset(false);
        if (hadTexture)
            doNotifyTextureChanged();
        logVulkanUnavailable(reason, renderTexture);
    }

    // Resource failure on a supported canvas. No pass has started yet, so
    // discard the candidate and release the failed allocation before retry.
    void failVulkanPreparation(const char *reason, QRhiTexture *renderTexture)
    {
        if (auto *frame = canvasFrame())
            frame->valid = false;
        setVulkanUnavailable(reason, renderTexture);
    }

    // Render-time failure after the outer pass may already have been ended.
    // Keep the target and resources alive so passGuard can still resume the
    // outer pass; Qt continues recording into a valid pass, and the blitter is
    // retried/reset by the next prepare(). Never destroy the current target
    // from here.
    void disableVulkanForFrame(const char *reason, QRhiTexture *renderTexture) {
        vulkanReady = false;
        customBlurPrepared = false;
        customCache.valid = false;
        // A split pass has already changed the canvas. Resume it for QRhi,
        // but never publish the incomplete image or its content version.
        if (auto *frame = canvasFrame())
            frame->valid = false;
        logVulkanUnavailable(reason, renderTexture);
    }

    void renderVulkan(QRhiTexture *currentTexture, QRhiTexture *backdropTexture,
                      const QVector<QRect> &scissors, bool reuse) {
        if (!vulkanReady || !vulkanResumeTarget)
            return;
        const bool hasRotation = geometry.resample;

        // Nothing consumes the backdrop snapshot when there is no content to
        // draw, so the canvas copy and the pass split can be skipped entirely.
        if (!contentNode)
            return;

        WVulkanTrace::ScopedWork blitterWork(WVulkanTrace::enabled() ? renderWindow() : nullptr,
                                             WVulkanTrace::Work::Blitter);
        const quint64 passSequence = ++vulkanPassSequence;

        auto cb = commandBuffer();
        if (!cb) {
            disableVulkanForFrame("missing current QRhi command buffer", currentTexture);
            return;
        }
        if (hasRotation
            && (!renderData || !renderData->rt
                || (!vulkanRotationDirect && !renderData->scratchTexture))) {
            disableVulkanForFrame("rotated backdrop resources are incomplete", currentTexture);
            return;
        }

        // prepare() already rejects this combination; keep a render-time guard
        // so a texture flag change can never turn into an invalid copy.
        if (!vulkanDirect && !(hasRotation && vulkanRotationDirect)
            && !currentTexture->flags().testFlag(QRhiTexture::UsedAsTransferSource)) {
            disableVulkanForFrame(
                "canvas cannot be copied and direct sampling is unavailable",
                currentTexture);
            return;
        }

        if (reuse || vulkanDirect || (hasRotation && vulkanRotationDirect)) {
            // A cached texture can be sampled as-is. Direct sampling reads
            // the canvas itself, so the outer pass must end first in all cases.
            if (WVulkanTrace::enabled()) {
                qCDebug(lcWlRenderBuffer).noquote()
                    << QStringLiteral("VKTRACE event=blitter-pass node=%1 sequence=%2 phase=end-main commandBuffer=%3 current=%4 backdrop=%5 resume=%6 copy=0 rotationDirect=%7")
                           .arg(quintptr(this), 0, 16)
                           .arg(passSequence)
                           .arg(quintptr(cb), 0, 16)
                           .arg(quintptr(currentTexture), 0, 16)
                           .arg(quintptr(backdropTexture), 0, 16)
                           .arg(quintptr(vulkanResumeTarget), 0, 16)
                           .arg(vulkanRotationDirect);
            }
            cb->endPass();
        } else {
            auto rub = currentTexture->rhi()->nextResourceUpdateBatch();
            QRhiTextureCopyDescription copyDescription;
            copyDescription.setPixelSize(geometry.copy.size());
            copyDescription.setSourceTopLeft(geometry.copy.topLeft());
            rub->copyTexture(hasRotation ? renderData->scratchTexture.get() : backdropTexture,
                             currentTexture,
                             copyDescription);

            if (WVulkanTrace::enabled()) {
                qCDebug(lcWlRenderBuffer).noquote()
                    << QStringLiteral("VKTRACE event=blitter-pass node=%1 sequence=%2 phase=end-main-and-copy commandBuffer=%3 current=%4 backdrop=%5 resume=%6 copy=1")
                           .arg(quintptr(this), 0, 16)
                           .arg(passSequence)
                           .arg(quintptr(cb), 0, 16)
                           .arg(quintptr(currentTexture), 0, 16)
                           .arg(quintptr(backdropTexture), 0, 16)
                           .arg(quintptr(vulkanResumeTarget), 0, 16);
            }

            // Vulkan cannot copy an image while it is an active color attachment.
            // Split the outer pass, keep every operation on Qt's command buffer,
            // then resume on a render-pass-compatible target that loads the shared
            // color attachment. Any stencil masks are regenerated on demand.
            cb->endPass(rub);
        }
        bool outerPassActive = false;
        const auto passFlags = QRhiCommandBuffer::DoNotTrackResourcesForCompute;
        const auto resumeOuterPass = [&] {
            if (outerPassActive)
                return;
            if (Q_UNLIKELY(!vulkanResumeTarget)) {
                qCCritical(lcWlRenderBuffer)
                    << "Cannot resume the Vulkan outer render pass: target is null";
                return;
            }
            // The resumed pass LOADs the shared colour attachment after the
            // effect layer passes have sampled it. Qt's pass resource tracker
            // records the SHADER_READ_ONLY -> COLOR_ATTACHMENT_OPTIMAL
            // transition before the pass begins, which orders those reads
            // before the load; the canonical subpass dependency covers the
            // copy path's TRANSFER_WRITE. See
            // WRenderHelper's newCompatibleRenderPassDescriptor().
            cb->beginPass(vulkanResumeTarget,
                          Qt::transparent,
                          QRhiDepthStencilClearValue(1.0f, 0),
                          nullptr,
                          passFlags);
            outerPassActive = true;
            if (WVulkanTrace::enabled()) {
                qCDebug(lcWlRenderBuffer).noquote()
                    << QStringLiteral("VKTRACE event=blitter-pass node=%1 sequence=%2 phase=resume-main commandBuffer=%3 resume=%4")
                           .arg(quintptr(this), 0, 16)
                           .arg(passSequence)
                           .arg(quintptr(cb), 0, 16)
                           .arg(quintptr(vulkanResumeTarget), 0, 16);
            }
        };
        const auto passGuard = qScopeGuard(resumeOuterPass);

        auto *frame = canvasFrame();
        if (hasRotation) {
            if (!renderVulkanRotation(currentTexture, backdropTexture, cb, passFlags,
                                      passSequence, frame)) {
                return;
            }
            if (frame && !frame->valid)
                return;
        }

        if (sgTexture()->rhiTexture() != backdropTexture)
            sgTexture()->setTexture(backdropTexture);

        // Report every rendered frame, like the GLES2 path below and DTK's own
        // backdrop node. The snapshot texture is reused across frames (the
        // manager keys it by format/flags/size), so its pointer stops
        // changing after the first frame. Consumers that sample it through a
        // layer need the notification to re-grab that layer: with
        // layer.enabled + Shape.fillItem - which is what any window with
        // rounded corners uses - Qt only re-grabs on textureChanged, and the
        // blur would otherwise freeze on the first frame.
        if (!reuse)
            doNotifyTextureChanged();

        if (!contentNode)
            return;

        if (!vulkanContentRenderer) {
            disableVulkanForFrame(
                "missing Vulkan content inline renderer", currentTexture);
            return;
        }

        auto currentRenderer = maybeBufferRenderer();
        if (!currentRenderer) {
            disableVulkanForFrame(
                "missing current WBufferRenderer", currentTexture);
            return;
        }

        QSGNode *childContainer = nullptr;
        if (clipList() || inheritedOpacity() < 1.0) {
            if (!node)
                node.reset(new Node);

            node->opacityNode.setOpacity(inheritedOpacity());
            node->transformNode.setMatrix(*this->matrix());
            childContainer = &node->opacityNode;
            overrideChildNodesTo(contentNode, childContainer);
        }

        const auto childGuard = qScopeGuard([&] {
            if (childContainer) {
                // The temporary wrapper borrows the content subtree. Detach
                // the dedicated renderer while the borrowed nodes are still
                // below its root, then restore their real parent.
                if (vulkanContentRenderer)
                    vulkanContentRenderer->detachRoot();
                restoreChildNodesTo(childContainer, contentNode);
            }
        });

        QSGRootNode *contentRenderRoot = nullptr;
        QMatrix4x4 contentMatrix;
        if (childContainer) {
            contentRenderRoot = &node->rootNode;
        } else {
            node.reset();
            contentRenderRoot = contentNode;
            contentMatrix = *this->matrix();
        }

        if (!vulkanContentRenderer->sync(
                currentTexture->pixelSize(),
                contentRenderRoot,
                contentMatrix,
                *projectionMatrix(),
                currentRenderer->renderer())) {
            disableVulkanForFrame(
                "failed to synchronize the Vulkan content inline renderer",
                currentTexture);
            return;
        }
        if (!vulkanContentRenderer->prepareInline(vulkanResumeTarget, cb, frame, clipList(), scissors)) {
            disableVulkanForFrame(
                "failed to prepare the Vulkan content inline renderer",
                currentTexture);
            return;
        }

        resumeOuterPass();
        vulkanContentRenderer->renderInline();
        if (WVulkanTrace::enabled()) {
            qCDebug(lcWlRenderBuffer).noquote()
                << QStringLiteral("VKTRACE event=blitter-pass node=%1 sequence=%2 phase=content-complete renderer=%3 root=%4")
                       .arg(quintptr(this), 0, 16)
                       .arg(passSequence)
                       .arg(quintptr(vulkanContentRenderer->renderer()), 0, 16)
                       .arg(quintptr(vulkanContentRenderer->rootNode()), 0, 16);
        }
    }

    bool loadCustomBlurShaders(QShader &downVs, QShader &downFs,
                               QShader &finalVs, QShader &finalFs,
                               QShader &compositeVs, QShader &compositeFs)
    {
        static const QShader sDownVs = QSGMaterialShaderPrivate::loadShader(
            QStringLiteral(":/waylib/shaders/backdrop_blur_downsample.vert.qsb"));
        static const QShader sDownFs = QSGMaterialShaderPrivate::loadShader(
            QStringLiteral(":/waylib/shaders/backdrop_blur_downsample.frag.qsb"));
        static const QShader sFinalVs = QSGMaterialShaderPrivate::loadShader(
            QStringLiteral(":/waylib/shaders/backdrop_blur_final.vert.qsb"));
        static const QShader sFinalFs = QSGMaterialShaderPrivate::loadShader(
            QStringLiteral(":/waylib/shaders/backdrop_blur_final.frag.qsb"));
        static const QShader sCompositeVs = QSGMaterialShaderPrivate::loadShader(
            QStringLiteral(":/waylib/shaders/backdrop_blur_composite.vert.qsb"));
        static const QShader sCompositeFs = QSGMaterialShaderPrivate::loadShader(
            QStringLiteral(":/waylib/shaders/backdrop_blur_composite.frag.qsb"));
        downVs = sDownVs;
        downFs = sDownFs;
        finalVs = sFinalVs;
        finalFs = sFinalFs;
        compositeVs = sCompositeVs;
        compositeFs = sCompositeFs;
        return downVs.isValid() && downFs.isValid()
            && finalVs.isValid() && finalFs.isValid()
            && compositeVs.isValid() && compositeFs.isValid();
    }

    void cleanupCustomBlurResources()
    {
        releaseRhiResourceLater(customRes.downPs);
        releaseRhiResourceLater(customRes.finalPs);
        releaseRhiResourceLater(customRes.compositePs);
        releaseRhiResourceLater(customRes.compositeStencilPs);
        for (auto &srb : customRes.downSrbs)
            releaseRhiResourceLater(srb);
        releaseRhiResourceLater(customRes.finalSrb);
        releaseRhiResourceLater(customRes.compositeSrb);
        for (auto &ubuf : customRes.downUbufs)
            releaseRhiResourceLater(ubuf);
        releaseRhiResourceLater(customRes.finalUbuf);
        releaseRhiResourceLater(customRes.compositeUbuf);
        for (auto &rt : customRes.levelRts)
            releaseRhiRenderTargetLater(rt);
        releaseRhiRenderTargetLater(customRes.finalRt);
        for (auto &texture : customRes.levelTextures)
            releaseRhiResourceLater(texture);
        releaseRhiResourceLater(customRes.finalTex);
        releaseRhiResourceLater(customRes.sampler);
        customRes = CustomBlurResources{};
        customCache.valid = false;
        customLastFinalValid = false;
        customLastCompositeValid = false;
    }

    static bool createCustomBlurTarget(QRhiTexture *texture,
                                       QRhiTextureRenderTarget *&rt,
                                       const QByteArray &name)
    {
        auto *newRt = texture->rhi()->newTextureRenderTarget(
            QRhiTextureRenderTargetDescription(texture));
        auto rp = WRenderHelper::newCompatibleRenderPassDescriptor(newRt, name);
        if (!rp) {
            delete newRt;
            return false;
        }
        newRt->setRenderPassDescriptor(rp.release());
        newRt->setName(name);
        if (!newRt->create()) {
            delete newRt->renderPassDescriptor();
            newRt->setRenderPassDescriptor(nullptr);
            delete newRt;
            return false;
        }
        rt = newRt;
        return true;
    }

    bool updateCustomBlurSourceBindings(QRhiTexture *sourceTexture)
    {
        if (!customRes.valid || !sourceTexture)
            return false;
        if (customRes.boundSource == sourceTexture)
            return true;
        const auto fragment = QRhiShaderResourceBinding::FragmentStage;
        if (!customRes.downSrbs.isEmpty()) {
            customRes.downSrbs[0]->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(0, fragment,
                                                         customRes.downUbufs[0]),
                QRhiShaderResourceBinding::sampledTexture(1, fragment,
                                                          sourceTexture,
                                                          customRes.sampler),
            });
            customRes.downSrbs[0]->updateResources();
        }
        QVarLengthArray<QRhiShaderResourceBinding, 8> bindings;
        bindings.append(QRhiShaderResourceBinding::uniformBuffer(
            0, fragment, customRes.finalUbuf));
        bindings.append(QRhiShaderResourceBinding::sampledTexture(
            1, fragment, sourceTexture, customRes.sampler));
        for (int level = 1; level <= 5; ++level) {
            QRhiTexture *texture = level <= customRes.levelTextures.size()
                ? customRes.levelTextures.at(level - 1) : sourceTexture;
            bindings.append(QRhiShaderResourceBinding::sampledTexture(
                level + 1, fragment, texture, customRes.sampler));
        }
        customRes.finalSrb->setBindings(bindings.cbegin(), bindings.cend());
        customRes.finalSrb->updateResources();
        customRes.boundSource = sourceTexture;
        return true;
    }

    QSize customBlurTargetSize() const
    {
        return geometry.size;
    }

    bool ensureCustomBlurResources(QRhi *rhi, QRhiTexture *sourceTexture,
                                   const QSize &targetSize, int levels,
                                   const QVector<QSizeF> &levelLogicalSizes,
                                   const QVector<QSize> &levelSizes)
    {
        const QRhiTexture::Format sourceFormat = sourceTexture->format();
        const bool srgb = sourceTexture->flags().testFlag(QRhiTexture::sRGB);
        const QRhiTexture::Flags srgbFlag = srgb ? QRhiTexture::sRGB
                                                : QRhiTexture::Flags{};
        QRhiTexture::Format format = sourceFormat;
        if (!rhi->isTextureFormatSupported(
                format, QRhiTexture::RenderTarget | srgbFlag)) {
            format = QRhiTexture::RGBA8;
        }
        if (!rhi->isTextureFormatSupported(
                format, QRhiTexture::RenderTarget | srgbFlag)) {
            return false;
        }
        auto *outerRp = renderTarget() ? renderTarget()->renderPassDescriptor() : nullptr;
        const QVector<quint32> outerRpFormat = outerRp ? outerRp->serializedFormat()
                                                       : QVector<quint32>{};
        const int outerSampleCount = renderTarget() ? renderTarget()->sampleCount() : 1;
        const bool recreate =
            !customRes.valid || customRes.rhi != rhi || customRes.format != format
            || customRes.sourceFormat != sourceFormat || customRes.srgb != srgb
            || customRes.targetSize != targetSize || customRes.levelCount != levels
            || customRes.levelLogicalSizes != levelLogicalSizes
            || customRes.levelSizes != levelSizes
            || customRes.outerRpFormat != outerRpFormat
            || customRes.outerSampleCount != outerSampleCount;
        if (!recreate)
            return true;

        cleanupCustomBlurResources();
        if (!outerRp || !renderTarget())
            return false;

        QShader downVs, downFs, finalVs, finalFs, compositeVs, compositeFs;
        if (!loadCustomBlurShaders(downVs, downFs, finalVs, finalFs,
                                   compositeVs, compositeFs)) {
            qCWarning(lcWlRenderBuffer) << "Failed to load Vulkan backdrop blur shaders";
            return false;
        }

        customRes.rhi = rhi;
        customRes.format = format;
        customRes.sourceFormat = sourceFormat;
        customRes.srgb = srgb;
        customRes.targetSize = targetSize;
        customRes.levelCount = levels;
        customRes.levelLogicalSizes = levelLogicalSizes;
        customRes.levelSizes = levelSizes;
        customRes.outerRpFormat = outerRpFormat;
        customRes.outerSampleCount = outerSampleCount;

        customRes.sampler = rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear,
                                            QRhiSampler::Linear, QRhiSampler::ClampToEdge,
                                            QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
        customRes.sampler->setName(QByteArrayLiteral("WaylibBackdropBlurSampler"));
        if (!customRes.sampler->create())
            return false;

        const QRhiTexture::Flags textureFlags =
            QRhiTexture::RenderTarget | srgbFlag;
        const auto makeTexture = [&](const QSize &size, const QByteArray &name) -> QRhiTexture * {
            auto *texture = rhi->newTexture(format, size, 1, textureFlags);
            texture->setName(name);
            if (!texture->create()) {
                delete texture;
                return nullptr;
            }
            return texture;
        };
        const auto makeUniformBuffer = [&](int size, const QByteArray &name) -> QRhiBuffer * {
            auto *buffer = rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, size);
            buffer->setName(name);
            if (!buffer->create()) {
                delete buffer;
                return nullptr;
            }
            return buffer;
        };

        for (int i = 0; i < levels; ++i) {
            const QByteArray suffix = QByteArray::number(i + 1);
            auto *texture = makeTexture(customRes.levelSizes.at(i),
                                        QByteArrayLiteral("WaylibBackdropBlurLevel") + suffix);
            if (!texture)
                return false;
            customRes.levelTextures.append(texture);
            auto *rt = static_cast<QRhiTextureRenderTarget *>(nullptr);
            if (!createCustomBlurTarget(
                    texture, rt,
                    QByteArrayLiteral("WaylibBackdropBlurLevelRt") + suffix)) {
                return false;
            }
            customRes.levelRts.append(rt);
        }

        customRes.finalTex = makeTexture(targetSize,
                                         QByteArrayLiteral("WaylibBackdropBlurFinal"));
        if (!customRes.finalTex
            || !createCustomBlurTarget(customRes.finalTex, customRes.finalRt,
                                       QByteArrayLiteral("WaylibBackdropBlurFinalRt"))) {
            return false;
        }

        const auto fragment = QRhiShaderResourceBinding::FragmentStage;
        for (int i = 0; i < levels; ++i) {
            const QByteArray suffix = QByteArray::number(i + 1);
            auto *ubuf = makeUniformBuffer(sizeof(BackdropBlurDownUniforms),
                                           QByteArrayLiteral("WaylibBackdropBlurDownUbuf") + suffix);
            if (!ubuf)
                return false;
            customRes.downUbufs.append(ubuf);
            auto *srb = rhi->newShaderResourceBindings();
            srb->setName(QByteArrayLiteral("WaylibBackdropBlurDownSrb") + suffix);
            QRhiTexture *input = i == 0 ? sourceTexture : customRes.levelTextures.at(i - 1);
            srb->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(0, fragment, ubuf),
                QRhiShaderResourceBinding::sampledTexture(1, fragment, input,
                                                          customRes.sampler),
            });
            if (!srb->create()) {
                delete srb;
                return false;
            }
            customRes.downSrbs.append(srb);
        }

        customRes.finalUbuf = makeUniformBuffer(
            sizeof(BackdropBlurFinalUniforms),
            QByteArrayLiteral("WaylibBackdropBlurFinalUbuf"));
        if (!customRes.finalUbuf)
            return false;
        customRes.finalSrb = rhi->newShaderResourceBindings();
        customRes.finalSrb->setName(QByteArrayLiteral("WaylibBackdropBlurFinalSrb"));
        {
            QVarLengthArray<QRhiShaderResourceBinding, 8> bindings;
            bindings.append(QRhiShaderResourceBinding::uniformBuffer(
                0, fragment, customRes.finalUbuf));
            bindings.append(QRhiShaderResourceBinding::sampledTexture(
                1, fragment, sourceTexture, customRes.sampler));
            for (int level = 1; level <= 5; ++level) {
                QRhiTexture *texture = level <= customRes.levelTextures.size()
                    ? customRes.levelTextures.at(level - 1) : sourceTexture;
                bindings.append(QRhiShaderResourceBinding::sampledTexture(
                    level + 1, fragment, texture, customRes.sampler));
            }
            customRes.finalSrb->setBindings(bindings.cbegin(), bindings.cend());
        }
        if (!customRes.finalSrb->create())
            return false;

        customRes.compositeUbuf = makeUniformBuffer(
            sizeof(BackdropBlurCompositeUniforms),
            QByteArrayLiteral("WaylibBackdropBlurCompositeUbuf"));
        if (!customRes.compositeUbuf)
            return false;
        customRes.compositeSrb = rhi->newShaderResourceBindings();
        customRes.compositeSrb->setName(QByteArrayLiteral("WaylibBackdropBlurCompositeSrb"));
        customRes.compositeSrb->setBindings({
            QRhiShaderResourceBinding::uniformBuffer(
                0, QRhiShaderResourceBinding::VertexStage, customRes.compositeUbuf),
            QRhiShaderResourceBinding::sampledTexture(
                1, fragment, customRes.finalTex, customRes.sampler),
        });
        if (!customRes.compositeSrb->create())
            return false;

        QRhiVertexInputLayout emptyInput;
        auto makePipeline = [&](const QShader &vs, const QShader &fs,
                                QRhiShaderResourceBindings *srb,
                                QRhiRenderPassDescriptor *rp,
                                QRhiGraphicsPipeline *&out,
                                const QByteArray &name,
                                bool composite, bool stencil) {
            auto *ps = rhi->newGraphicsPipeline();
            ps->setName(name);
            ps->setTopology(QRhiGraphicsPipeline::TriangleStrip);
            ps->setCullMode(QRhiGraphicsPipeline::None);
            ps->setShaderStages({ { QRhiShaderStage::Vertex, vs },
                                  { QRhiShaderStage::Fragment, fs } });
            ps->setVertexInputLayout(emptyInput);
            ps->setShaderResourceBindings(srb);
            ps->setRenderPassDescriptor(rp);
            QRhiGraphicsPipeline::TargetBlend blend;
            blend.enable = composite;
            blend.srcColor = QRhiGraphicsPipeline::One;
            blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
            blend.srcAlpha = QRhiGraphicsPipeline::One;
            blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
            ps->setTargetBlends({ blend });
            ps->setSampleCount(composite ? outerSampleCount : 1);
            QRhiGraphicsPipeline::Flags flags = QRhiGraphicsPipeline::UsesScissor;
            if (composite && stencil) {
                flags |= QRhiGraphicsPipeline::UsesStencilRef;
                ps->setStencilTest(true);
                QRhiGraphicsPipeline::StencilOpState op;
                op.compareOp = QRhiGraphicsPipeline::Equal;
                op.failOp = QRhiGraphicsPipeline::Keep;
                op.depthFailOp = QRhiGraphicsPipeline::Keep;
                op.passOp = QRhiGraphicsPipeline::Keep;
                ps->setStencilFront(op);
                ps->setStencilBack(op);
                ps->setStencilReadMask(0xFF);
                ps->setStencilWriteMask(0x00);
            }
            ps->setFlags(flags);
            if (!ps->create()) {
                delete ps;
                return false;
            }
            out = ps;
            return true;
        };

        if (levels > 0) {
            if (!makePipeline(downVs, downFs, customRes.downSrbs[0],
                              customRes.levelRts[0]->renderPassDescriptor(),
                              customRes.downPs,
                              QByteArrayLiteral("WaylibBackdropBlurDown"),
                              false, false)) {
                return false;
            }
        }
        if (!makePipeline(finalVs, finalFs, customRes.finalSrb,
                          customRes.finalRt->renderPassDescriptor(),
                          customRes.finalPs,
                          QByteArrayLiteral("WaylibBackdropBlurFinal"),
                          false, false)) {
            return false;
        }
        if (!makePipeline(compositeVs, compositeFs, customRes.compositeSrb,
                          outerRp, customRes.compositePs,
                          QByteArrayLiteral("WaylibBackdropBlurComposite"),
                          true, false)) {
            return false;
        }
        bool outerHasDepthStencil = false;
        if (renderTarget()->resourceType() == QRhiResource::TextureRenderTarget) {
            const auto desc = static_cast<QRhiTextureRenderTarget *>(renderTarget())->description();
            outerHasDepthStencil = desc.depthTexture() || desc.depthStencilBuffer();
        }
        if (outerHasDepthStencil
            && !makePipeline(compositeVs, compositeFs, customRes.compositeSrb,
                             outerRp, customRes.compositeStencilPs,
                             QByteArrayLiteral("WaylibBackdropBlurCompositeStencil"),
                             true, true)) {
            return false;
        }

        customRes.valid = true;
        customRes.boundSource = sourceTexture;
        return true;
    }

    bool prepareCustomBlur(QRhiTexture *canvasTexture, QRhiTexture *sourceTexture)
    {
        customBlurPrepared = false;
        customPreparedReuse = false;
        auto *cb = commandBuffer();
        if (!customBlurActive || !cb || !sourceTexture || !renderTarget())
            return false;
        QRhi *rhi = sourceTexture->rhi();
        if (!rhi || rhi->backend() != QRhi::Vulkan)
            return false;

        const QSize targetSize = customBlurTargetSize();
        if (targetSize.isEmpty() || m_rect.width() <= 0 || m_rect.height() <= 0)
            return false;

        const bool directSource = sourceTexture == canvasTexture;
        QRectF sourceRect(0, 0, 1, 1);
        if (directSource) {
            const QSize canvasSize = canvasTexture->pixelSize();
            if (canvasSize.isEmpty() || geometry.copy.isEmpty())
                return false;
            sourceRect = QRectF(qreal(geometry.copy.x()) / canvasSize.width(),
                                qreal(geometry.copy.y()) / canvasSize.height(),
                                qreal(geometry.copy.width()) / canvasSize.width(),
                                qreal(geometry.copy.height()) / canvasSize.height());
        }

        const WVulkanBlurParams &p = m_vulkanBlurParams;
        const int levels = (p.blurEnabled && p.blurMax > 0)
            ? (p.blurMax > 32 ? 5 : (p.blurMax > 16 ? 4 : 3))
            : 0;
        QVector<QSizeF> levelLogicalSizes;
        QVector<QSize> levelSizes;
        levelLogicalSizes.reserve(levels);
        levelSizes.reserve(levels);
        QSizeF logicalSize(std::ceil(m_rect.width() / 16.0) * 8.0,
                           std::ceil(m_rect.height() / 16.0) * 8.0);
        for (int i = 0; i < levels; ++i) {
            levelLogicalSizes.append(logicalSize);
            const QSize physical(qMax(1, int(std::ceil(logicalSize.width()
                                                       * geometry.density.x()))),
                                 qMax(1, int(std::ceil(logicalSize.height()
                                                       * geometry.density.y()))));
            levelSizes.append(physical);
            logicalSize *= 0.5;
        }

        if (!ensureCustomBlurResources(rhi, sourceTexture, targetSize, levels,
                                       levelLogicalSizes, levelSizes)) {
            cleanupCustomBlurResources();
            return false;
        }

        auto *output = maybeBufferRenderer();
        auto *batch = output ? output->batchRenderer() : nullptr;
        WSGBatchRenderer::Renderer::BackdropRevision revision { };
        if (batch && batch->passStatus().valid && !geometry.resample && !clipList()) {
            QRect sampleScissor = geometry.copy;
            if (!canvasTexture->rhi()->isYUpInFramebuffer()) {
                sampleScissor.moveTop(canvasTexture->pixelSize().height()
                                      - sampleScissor.y() - sampleScissor.height());
            }
            revision = batch->backdropRevision(this, sampleScissor);
        }
        const bool reuse = revision.node && customCache.valid && output
            && customCache.output == output
            && customCache.node == revision.node && customCache.sample == revision.sample
            && customCache.scene == revision.scene
            && customCache.params == m_vulkanBlurParams
            && customCache.copy == geometry.copy && customCache.size == geometry.size
            && (!batch || !batch->lastFlushRegion().isFull);

        BackdropBlurCompositeUniforms cu {};
        const QMatrix4x4 mvp = *projectionMatrix() * *matrix();
        memcpy(cu.mvp, mvp.constData(), sizeof(cu.mvp));
        cu.params[0] = float(m_rect.width());
        cu.params[1] = float(m_rect.height());
        cu.params[2] = float(inheritedOpacity());
        const bool geomChanged = !customLastCompositeValid
            || memcmp(&cu, &customLastComposite, sizeof(cu)) != 0;

        BackdropBlurFinalUniforms fu {};
        float weights[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
        if (levels > 0) {
            const float lod = std::sqrt(std::max(0.0f,
                                                 float(p.blurAmount * p.blurMax / 64.0)))
                * 1.2f - 0.2f;
            const float centers[6] = { 0.1f, 0.3f, 0.5f, 0.7f, 0.9f, 1.1f };
            float sum = 0.0f;
            for (int i = 0; i < 6; ++i) {
                weights[i] = std::clamp(1.0f - std::fabs(lod - centers[i]) * 2.0f,
                                        0.0f, 1.0f);
                sum += weights[i];
            }
            if (sum > 0.0f) {
                for (float &w : weights)
                    w /= sum;
            } else {
                weights[0] = 1.0f;
            }
        }
        for (int i = 0; i < 4; ++i)
            fu.blurWeight1[i] = weights[i];
        fu.blurWeight2[0] = weights[4];
        fu.blurWeight2[1] = weights[5];
        fu.blurWeight2[2] = 0.0f;
        fu.blurWeight2[3] = 0.0f;
        fu.sourceRect[0] = float(sourceRect.x());
        fu.sourceRect[1] = float(sourceRect.y());
        fu.sourceRect[2] = float(sourceRect.width());
        fu.sourceRect[3] = float(sourceRect.height());
        fu.maskFrame[0] = float(p.frameRect.x());
        fu.maskFrame[1] = float(p.frameRect.y());
        fu.maskFrame[2] = float(p.frameRect.width());
        fu.maskFrame[3] = float(p.frameRect.height());
        const int regionCount = qMin(p.regionRects.size(), 64);
        const bool rounded = p.radius > 0.0 && p.frameRect.width() > 0
            && p.frameRect.height() > 0;
        fu.maskParams[0] = float(p.radius);
        fu.maskParams[1] = float(regionCount);
        fu.maskParams[2] = float(m_rect.width());
        fu.maskParams[3] = float(m_rect.height());
        fu.colorParams[0] = float(p.saturation);
        fu.colorParams[1] = float(levels);
        fu.colorParams[2] = rounded ? 1.0f : 0.0f;
        fu.colorParams[3] = regionCount > 0 ? 1.0f : 0.0f;
        for (int i = 0; i < regionCount; ++i) {
            const QRectF &r = p.regionRects.at(i);
            fu.maskRects[i][0] = float(r.x());
            fu.maskRects[i][1] = float(r.y());
            fu.maskRects[i][2] = float(r.width());
            fu.maskRects[i][3] = float(r.height());
        }
        const bool blurChanged = !customLastFinalValid
            || memcmp(&fu, &customLastFinal, sizeof(fu)) != 0;

        const bool skipOffscreen = reuse && !blurChanged;
        customPreparedReuse = skipOffscreen;
        customPreparedRevision = revision;
        customPreparedOutput = output;
        if (skipOffscreen) {
            if (geomChanged) {
                QRhiResourceUpdateBatch *rub = rhi->nextResourceUpdateBatch();
                rub->updateDynamicBuffer(customRes.compositeUbuf, 0, sizeof(cu), &cu);
                customLastComposite = cu;
                customLastCompositeValid = true;
                cb->resourceUpdate(rub);
            }
            customBlurPrepared = true;
            return true;
        }

        if (!updateCustomBlurSourceBindings(sourceTexture)) {
            cleanupCustomBlurResources();
            return false;
        }

        const bool needComposite = geomChanged || !customLastCompositeValid;
        const bool needFinal = blurChanged || !customLastFinalValid;
        const bool needDown = levels > 0;
        if (needComposite || needFinal || needDown) {
            QRhiResourceUpdateBatch *rub = rhi->nextResourceUpdateBatch();
            if (needDown) {
                for (int i = 0; i < levels; ++i) {
                    BackdropBlurDownUniforms du {};
                    const QRectF inputRect = i == 0 ? sourceRect
                                                    : QRectF(0, 0, 1, 1);
                    du.sourceRect[0] = float(inputRect.x());
                    du.sourceRect[1] = float(inputRect.y());
                    du.sourceRect[2] = float(inputRect.width());
                    du.sourceRect[3] = float(inputRect.height());
                    du.offset[0] = float((1.0 + p.blurMultiplier)
                                         / levelLogicalSizes.at(i).width());
                    du.offset[1] = float((1.0 + p.blurMultiplier)
                                         / levelLogicalSizes.at(i).height());
                    const QSize inputSize = i == 0
                        ? sourceTexture->pixelSize()
                        : customRes.levelSizes.at(i - 1);
                    du.pad[0] = 1.0f / qMax(1, inputSize.width());
                    du.pad[1] = 1.0f / qMax(1, inputSize.height());
                    rub->updateDynamicBuffer(customRes.downUbufs.at(i), 0,
                                             sizeof(du), &du);
                }
            }
            if (needFinal) {
                rub->updateDynamicBuffer(customRes.finalUbuf, 0, sizeof(fu), &fu);
                customLastFinal = fu;
                customLastFinalValid = true;
            }
            if (needComposite) {
                rub->updateDynamicBuffer(customRes.compositeUbuf, 0, sizeof(cu), &cu);
                customLastComposite = cu;
                customLastCompositeValid = true;
            }
            cb->resourceUpdate(rub);
        }

        customBlurPrepared = true;
        return true;
    }

    bool ensureCustomStencilPipeline()
    {
        if (customRes.compositeStencilPs)
            return true;
        if (!customRes.valid || !renderTarget())
            return false;
        QShader downVs, downFs, finalVs, finalFs, compositeVs, compositeFs;
        if (!loadCustomBlurShaders(downVs, downFs, finalVs, finalFs,
                                   compositeVs, compositeFs))
            return false;
        auto *ps = customRes.rhi->newGraphicsPipeline();
        ps->setName(QByteArrayLiteral("WaylibBackdropBlurCompositeStencil"));
        ps->setTopology(QRhiGraphicsPipeline::TriangleStrip);
        ps->setCullMode(QRhiGraphicsPipeline::None);
        ps->setShaderStages({ { QRhiShaderStage::Vertex, compositeVs },
                              { QRhiShaderStage::Fragment, compositeFs } });
        ps->setVertexInputLayout(QRhiVertexInputLayout());
        ps->setShaderResourceBindings(customRes.compositeSrb);
        ps->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
        QRhiGraphicsPipeline::TargetBlend blend;
        blend.enable = true;
        blend.srcColor = QRhiGraphicsPipeline::One;
        blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        blend.srcAlpha = QRhiGraphicsPipeline::One;
        blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        ps->setTargetBlends({ blend });
        ps->setSampleCount(renderTarget()->sampleCount());
        QRhiGraphicsPipeline::StencilOpState op;
        op.compareOp = QRhiGraphicsPipeline::Equal;
        op.failOp = QRhiGraphicsPipeline::Keep;
        op.depthFailOp = QRhiGraphicsPipeline::Keep;
        op.passOp = QRhiGraphicsPipeline::Keep;
        ps->setStencilTest(true);
        ps->setStencilFront(op);
        ps->setStencilBack(op);
        ps->setStencilReadMask(0xFF);
        ps->setStencilWriteMask(0x00);
        ps->setFlags(QRhiGraphicsPipeline::UsesScissor
                     | QRhiGraphicsPipeline::UsesStencilRef);
        if (!ps->create()) {
            delete ps;
            return false;
        }
        customRes.compositeStencilPs = ps;
        return true;
    }

    bool drawCustomBlurComposite(QRhiCommandBuffer *cb, QRhiTexture *currentTexture)
    {
        auto *output = maybeBufferRenderer();
        if (!output || !output->renderer())
            return false;
        auto *sgRenderer = output->renderer();
        const QRect viewport = sgRenderer->viewportRect();
        const QRect device = sgRenderer->deviceRect();
        if (viewport.width() <= 0 || viewport.height() <= 0)
            return false;
        cb->setViewport(QRhiViewport(viewport.x(),
                                     device.bottom() - viewport.bottom(),
                                     viewport.width(), viewport.height(), 0.0f, 1.0f));
        QRhiGraphicsPipeline *ps = customRes.compositePs;
        if (customStencilEnabled) {
            if (!ensureCustomStencilPipeline())
                return false;
            ps = customRes.compositeStencilPs;
            cb->setStencilRef(quint32(customStencilValue));
        }
        if (!ps)
            return false;
        if (customScissorEnabled) {
            const QRect &r = customScissorRect;
            cb->setScissor(QRhiScissor(r.x(), r.y(), r.width(), r.height()));
        } else {
            const QSize targetSize = currentTexture->pixelSize();
            cb->setScissor(QRhiScissor(0, 0, targetSize.width(), targetSize.height()));
        }
        cb->setGraphicsPipeline(ps);
        cb->setShaderResources(customRes.compositeSrb);
        cb->draw(4);
        return true;
    }

    void renderVulkanCustomBlur(QRhiTexture *currentTexture,
                                const QVector<QRect> &scissors)
    {
        Q_UNUSED(scissors);
        if (!vulkanReady || !customBlurPrepared || !customRes.valid)
            return;
        auto *cb = commandBuffer();
        if (!cb) {
            disableVulkanForFrame("missing current QRhi command buffer", currentTexture);
            return;
        }
        auto *output = customPreparedOutput.data();
        const auto revision = customPreparedRevision;
        const bool cacheHitAtEntry = customPreparedReuse;
        bool cacheUsable = customPreparedReuse;
        const bool hasRotation = geometry.resample;
        const quint64 passSequence = ++vulkanPassSequence;
        auto *frame = canvasFrame();

        if (!cacheUsable) {
            customCache.valid = false;
            if (hasRotation
                && (!renderData || !renderData->rt
                    || (!vulkanRotationDirect && !renderData->scratchTexture))) {
                disableVulkanForFrame("rotated backdrop resources are incomplete",
                                      currentTexture);
                return;
            }
            if (!vulkanDirect && !(hasRotation && vulkanRotationDirect)
                && !currentTexture->flags().testFlag(QRhiTexture::UsedAsTransferSource)) {
                disableVulkanForFrame(
                    "canvas cannot be copied and direct sampling is unavailable",
                    currentTexture);
                return;
            }
            if (!customRes.finalRt || !customRes.finalPs || !customRes.finalSrb
                || customRes.levelCount != customRes.levelRts.size()
                || customRes.levelRts.size() != customRes.levelTextures.size()
                || customRes.levelRts.size() != customRes.levelSizes.size()
                || customRes.levelRts.size() != customRes.downSrbs.size()
                || customRes.levelRts.size() != customRes.downUbufs.size()
                || (customRes.levelCount > 0 && !customRes.downPs)) {
                disableVulkanForFrame("Vulkan backdrop blur resources are incomplete",
                                      currentTexture);
                return;
            }
            if (WVulkanTrace::enabled()) {
                qCDebug(lcWlRenderBuffer).noquote()
                    << QStringLiteral("VKTRACE event=blitter-pass node=%1 sequence=%2 phase=end-main-custom commandBuffer=%3 current=%4 direct=%5")
                           .arg(quintptr(this), 0, 16).arg(passSequence)
                           .arg(quintptr(cb), 0, 16).arg(quintptr(currentTexture), 0, 16)
                           .arg(vulkanDirect);
            }

            bool outerPassActive = false;
            const auto passFlags = QRhiCommandBuffer::DoNotTrackResourcesForCompute;
            const auto resumeOuterPass = [&] {
                if (outerPassActive)
                    return;
                if (!vulkanResumeTarget) {
                    qCCritical(lcWlRenderBuffer)
                        << "Cannot resume the Vulkan outer render pass: target is null";
                    return;
                }
                cb->beginPass(vulkanResumeTarget, Qt::transparent,
                              QRhiDepthStencilClearValue(1.0f, 0), nullptr, passFlags);
                outerPassActive = true;
            };
            const auto passGuard = qScopeGuard(resumeOuterPass);
            bool outerEnded = false;
            const auto endOuter = [&](QRhiResourceUpdateBatch *rub = nullptr) {
                if (!outerEnded) {
                    cb->endPass(rub);
                    outerEnded = true;
                } else if (rub) {
                    cb->resourceUpdate(rub);
                }
            };

            if (hasRotation) {
                auto sourceEntry = vulkanTexture.lock();
                QRhiTexture *backdropTexture = sourceEntry ? sourceEntry->data : nullptr;
                if (!backdropTexture) {
                    disableVulkanForFrame("lost prepared backdrop texture", currentTexture);
                    return;
                }
                if (!vulkanRotationDirect) {
                    auto *rub = currentTexture->rhi()->nextResourceUpdateBatch();
                    QRhiTextureCopyDescription copyDescription;
                    copyDescription.setPixelSize(geometry.copy.size());
                    copyDescription.setSourceTopLeft(geometry.copy.topLeft());
                    copyDescription.setDestinationTopLeft(QPoint(0, 0));
                    rub->copyTexture(renderData->scratchTexture.get(), currentTexture,
                                     copyDescription);
                    endOuter(rub);
                } else {
                    endOuter();
                }
                if (!renderVulkanRotation(currentTexture, backdropTexture, cb, passFlags,
                                          passSequence, frame)) {
                    return;
                }
                if (frame && !frame->valid)
                    return;
            } else if (!vulkanDirect) {
                auto sourceEntry = vulkanTexture.lock();
                if (!sourceEntry) {
                    disableVulkanForFrame("lost prepared backdrop texture", currentTexture);
                    return;
                }
                auto *rub = currentTexture->rhi()->nextResourceUpdateBatch();
                QRhiTextureCopyDescription copyDescription;
                copyDescription.setPixelSize(geometry.copy.size());
                copyDescription.setSourceTopLeft(geometry.copy.topLeft());
                copyDescription.setDestinationTopLeft(QPoint(0, 0));
                rub->copyTexture(sourceEntry->data, currentTexture, copyDescription);
                endOuter(rub);
            } else {
                endOuter();
            }

            for (int i = 0; i < customRes.levelRts.size(); ++i) {
                const QSize levelSize = customRes.levelSizes.at(i);
                cb->beginPass(customRes.levelRts.at(i), Qt::transparent,
                              QRhiDepthStencilClearValue(1.0f, 0), nullptr, passFlags);
                cb->setGraphicsPipeline(customRes.downPs);
                cb->setShaderResources(customRes.downSrbs.at(i));
                cb->setViewport(QRhiViewport(0, 0, levelSize.width(),
                                             levelSize.height(), 0.0f, 1.0f));
                cb->setScissor(QRhiScissor(0, 0, levelSize.width(), levelSize.height()));
                cb->draw(4);
                cb->endPass();
            }

            cb->beginPass(customRes.finalRt, Qt::transparent,
                          QRhiDepthStencilClearValue(1.0f, 0), nullptr, passFlags);
            cb->setGraphicsPipeline(customRes.finalPs);
            cb->setShaderResources(customRes.finalSrb);
            cb->setViewport(QRhiViewport(0, 0, customRes.targetSize.width(),
                                         customRes.targetSize.height(), 0.0f, 1.0f));
            cb->setScissor(QRhiScissor(0, 0, customRes.targetSize.width(),
                                       customRes.targetSize.height()));
            cb->draw(4);
            cb->endPass();

            if (frame && !frame->valid) {
                customCache.valid = false;
                return;
            }
            resumeOuterPass();
            if (output) {
                customCache.valid = true;
                customCache.output = output;
                customCache.node = revision.node;
                customCache.sample = revision.sample;
                customCache.scene = revision.scene;
                customCache.params = m_vulkanBlurParams;
                customCache.copy = geometry.copy;
                customCache.size = geometry.size;
                customPreparedReuse = true;
                cacheUsable = true;
            }
        }
        Q_UNUSED(cacheUsable);

        if (!drawCustomBlurComposite(cb, currentTexture)) {
            customCache.valid = false;
            disableVulkanForFrame("failed to draw cached Vulkan backdrop blur",
                                  currentTexture);
            return;
        }
        const QRect copied = cacheHitAtEntry ? QRect() : geometry.copy;
        updateCopyInfo(copied.topLeft(), copied, currentTexture->pixelSize(),
                       geometry.size, cacheHitAtEntry);
        m_copyInfo.hasContent = true;
        if (WVulkanTrace::enabled() || !cacheHitAtEntry)
            doNotifyTextureChanged();
    }

    bool renderVulkanRotation(QRhiTexture *currentTexture,
                              QRhiTexture *backdropTexture,
                              QRhiCommandBuffer *cb,
                              QRhiCommandBuffer::BeginPassFlags passFlags,
                              quint64 passSequence,
                              WSGBatchRenderer::PassStatus *frame)
    {
        if (!vulkanRotationRenderer) {
            disableVulkanForFrame(
                "missing Vulkan rotation inline renderer", currentTexture);
            return false;
        }

        auto rotationSource = vulkanRotationDirect
            ? currentTexture
            : renderData->scratchTexture.get();
        renderData->texture.setTexture(rotationSource);
        renderData->texture.setTextureSize(rotationSource->pixelSize());

        // A scratch copy starts at the integer crop origin in canvas
        // coordinates. Both paths use the same continuous inverse map.
        const QRectF imageSourceRect(QPoint(), rotationSource->pixelSize());
        const QRectF imageRect = vulkanRotationDirect ? imageSourceRect : QRectF(geometry.copy);
        renderData->imageNode->setSourceRect(imageSourceRect);
        renderData->imageNode->setRect(imageRect);

        if (WVulkanTrace::enabled()) {
            qCDebug(lcWlRenderBuffer).noquote()
                << QStringLiteral("VKTRACE event=blitter-rotation-draw node=%1 sequence=%2 rectX=%3 rectY=%4 rectW=%5 rectH=%6 sourceX=%7 sourceY=%8 sourceW=%9 sourceH=%10 scratchW=%11 scratchH=%12 direct=%13")
                       .arg(quintptr(this), 0, 16)
                       .arg(passSequence)
                       .arg(imageRect.x(), 0, 'f', 3)
                       .arg(imageRect.y(), 0, 'f', 3)
                       .arg(imageRect.width(), 0, 'f', 3)
                       .arg(imageRect.height(), 0, 'f', 3)
                       .arg(imageSourceRect.x(), 0, 'f', 3)
                       .arg(imageSourceRect.y(), 0, 'f', 3)
                       .arg(imageSourceRect.width(), 0, 'f', 3)
                       .arg(imageSourceRect.height(), 0, 'f', 3)
                       .arg(rotationSource->pixelSize().width())
                       .arg(rotationSource->pixelSize().height())
                       .arg(vulkanRotationDirect);
        }

        if (!vulkanRotationRenderer->sync(
                backdropTexture->pixelSize(),
                &renderData->rootNode,
                geometry.canvasToLocal,
                {},
                nullptr,
                geometry.density)) {
            disableVulkanForFrame(
                "failed to synchronize the Vulkan rotation inline renderer",
                currentTexture);
            return false;
        }
        if (!vulkanRotationRenderer->prepareInline(renderData->rt.get(), cb, frame)) {
            disableVulkanForFrame(
                "failed to prepare the Vulkan rotation inline renderer",
                currentTexture);
            return false;
        }
        cb->beginPass(renderData->rt.get(),
                      Qt::transparent,
                      QRhiDepthStencilClearValue(1.0f, 0),
                      nullptr,
                      passFlags);
        vulkanRotationRenderer->renderInline();
        cb->endPass();
        if (frame && !frame->valid)
            return false;
        if (WVulkanTrace::enabled()) {
            qCDebug(lcWlRenderBuffer).noquote()
                << QStringLiteral("VKTRACE event=blitter-pass node=%1 sequence=%2 phase=rotation-complete renderer=%3 root=%4")
                       .arg(quintptr(this), 0, 16)
                       .arg(passSequence)
                       .arg(quintptr(vulkanRotationRenderer->renderer()), 0, 16)
                       .arg(quintptr(vulkanRotationRenderer->rootNode()), 0, 16);
        }
        return true;
    }

    void reset(bool notifyTexture = true) {
        cachedSample = {};
        cleanupCustomBlurResources();
        customCache = {};
        customBlurActive = false;
        customBlurPrepared = false;
        customPreparedReuse = false;
        if (renderData)
            renderData->rt.reset();

        const bool hadTexture = sgTexture()->rhiTexture();
        sgTexture()->setTexture(nullptr);
        sgTexture()->setNormalizedSubRect(QRectF(0, 0, 1, 1));
        if (hadTexture && notifyTexture)
            doNotifyTextureChanged();
        if (gles)
            gles->release(glesTexture);
        glesTexture.reset();
        if (vulkanTextures)
            vulkanTextures->release(vulkanTexture);
        vulkanTexture.reset();
        vulkanDirect = false;
        vulkanRotationDirect = false;
        vulkanDirectSubRect = QRectF(0, 0, 1, 1);
        vulkanDirectConsumer = nullptr;
        vulkanDirectSkipReason = nullptr;
    }

    void destroy() {
        reset(false);
        cleanupCustomBlurResources();
        // Inline renderers must detach from their roots before the temporary
        // root containers below are destroyed.
        vulkanContentRenderer.reset();
        vulkanRotationRenderer.reset();
        vulkanTextures = nullptr;
        renderData.reset();
        node.reset();
        gles = nullptr;
    }

    CustomBlurResources customRes;
    CustomBlurCache customCache;
    bool customBlurActive = false;
    bool customBlurPrepared = false;
    bool customPreparedReuse = false;
    WSGBatchRenderer::Renderer::BackdropRevision customPreparedRevision;
    QPointer<WBufferRenderer> customPreparedOutput;
    BackdropBlurCompositeUniforms customLastComposite {};
    bool customLastCompositeValid = false;
    BackdropBlurFinalUniforms customLastFinal {};
    bool customLastFinalValid = false;
    bool customScissorEnabled = false;
    bool customStencilEnabled = false;
    int customStencilValue = 0;
    QRect customScissorRect;
    BackdropGeometry geometry;
    BackdropSample cachedSample;
    QRect sampleRect;
    DataManagerPointer<GlesRenderer> gles;
    std::weak_ptr<GlesRenderer::Data> glesTexture;
    bool glesReady = false;
    DataManagerPointer<VulkanTextureManager> vulkanTextures;
    std::weak_ptr<VulkanTextureManager::Data> vulkanTexture;
    bool vulkanReady = false;
    bool vulkanUnavailableLogged = false;
    bool vulkanDirect = false;
    bool vulkanRotationDirect = false;
    QRectF vulkanDirectSubRect{0, 0, 1, 1};
    QPointer<QQuickItem> vulkanDirectConsumer;
    const char *vulkanDirectSkipReason = nullptr;
    const char *vulkanDirectSkipLogged = nullptr;
    quint64 vulkanPassSequence = 0;
    QRhiTextureRenderTarget *vulkanResumeTarget = nullptr;
    std::unique_ptr<VulkanInlineRenderer> vulkanContentRenderer;
    std::unique_ptr<VulkanInlineRenderer> vulkanRotationRenderer;

    struct Node {
        Node() {
            transformNode.setFlag(QSGNode::OwnedByParent, false);
            opacityNode.setFlag(QSGNode::OwnedByParent, false);
            rootNode.setFlag(QSGNode::OwnedByParent, false);
            transformNode.appendChildNode(&opacityNode);
            rootNode.appendChildNode(&transformNode);
        }

        QSGRootNode rootNode;
        QSGTransformNode transformNode;
        QSGOpacityNode opacityNode;
    };

    std::unique_ptr<Node> node;
    QSGRootNode *contentNode = nullptr;

    struct RenderData {
        struct QRhiTextureRenderTargetDeleter {
            inline void operator()(QRhiTextureRenderTarget *pointer) const {
                if (pointer) {
                    delete pointer->renderPassDescriptor();
                    pointer->setRenderPassDescriptor(nullptr);
                    pointer->deleteLater();
                }
            }
        };

        std::unique_ptr<QRhiTextureRenderTarget, QRhiTextureRenderTargetDeleter> rt;
        std::unique_ptr<QRhiTexture> scratchTexture;
        QSGRootNode rootNode;
        QSGImageNode *imageNode = nullptr;
        QSGPlainTexture texture;
    };

    std::unique_ptr<RenderData> renderData;

    struct Texture : public QSGDynamicTexture {
        void setTexture(QRhiTexture *texture) {
            if (texture)
                m_textureSize = texture->pixelSize();
            m_texture = texture;
        }

        void setNormalizedSubRect(const QRectF &rect) {
            m_normalizedSubRect = rect;
        }

        QRectF normalizedTextureSubRect() const override {
            return m_normalizedSubRect;
        }

        bool updateTexture() override {
            return true;
        }

        qint64 comparisonKey() const override {
            if (m_texture)
                return qint64(m_texture);

            return qint64(this);
        }

        QRhiTexture *rhiTexture() const override {
            return m_texture;
        }

        QSize textureSize() const override {
            return m_textureSize;
        }

        bool hasAlphaChannel() const override {
            return true;
        }

        bool hasMipmaps() const override {
            return mipmapFiltering() != QSGTexture::None;
        }

        QRhiTexture *m_texture = nullptr;
        QSize m_textureSize;
        QRectF m_normalizedSubRect{0, 0, 1, 1};
    };

    inline Texture *sgTexture() const {
        return static_cast<Texture*>(m_texture.get());
    }
};

QSGTexture *WRenderBufferNode::texture() const
{
    return m_texture.data();
}

bool WRenderBufferNode::hasValidBackdropSnapshot(quint64, quint64, quint64) const
{
    return false;
}

WRenderBufferNode *WRenderBufferNode::createRhiNode(QQuickItem *item)
{
    auto node = new RhiNode(item);
    return node;
}

class Q_DECL_HIDDEN SoftwareNode : public WRenderBufferNode {
public:
    SoftwareNode(QQuickItem *item)
        : WRenderBufferNode(item, new QSGPlainTexture)
    {
        texture()->setOwnsTexture(false);
        // Ensuse always render on software renderer
        texture()->setHasAlphaChannel(true);
    }

    ~SoftwareNode() {
        destroy();
    }

    void releaseResources() override {
        destroy();
    }

    QImage toImage() const override
    {
        return image ? *image : QImage();
    }

    void render([[maybe_unused]] const RenderState *state) override {
        auto window = renderWindow();
        if (!window)
            return;
        QSGRendererInterface *rif = window->rendererInterface();
        QPainter *p = static_cast<QPainter *>(rif->getResource(window,
                                                               QSGRendererInterface::PainterResource));
        Q_ASSERT(p);

        // QSGRenderNode::matrix() is the live item-to-root transform for
        // this render().
        if (const QMatrix4x4 *nodeMatrix = matrix())
            m_sceneMatrix = *nodeMatrix;
        const auto matrix = m_sceneMatrix;

        const bool hasRotation = matrix.flags().testAnyFlags(QMatrix4x4::Rotation2D | QMatrix4x4::Rotation);
        QSizeF size;

        if (hasRotation) {
            size = mapSize(m_rect, matrix);
        } else {
            size = matrix.mapRect(m_rect).size();
        }

        if (size.isEmpty()) {
            reset();
            return;
        }

        const qreal dpr = effectiveDevicePixelRatio();
        size *= dpr;
        const QSize pixelSize = size.toSize();
        const auto device = p->device();

        QImage sourceImage;
        QPixmap sourcePixmap;

        if (Q_LIKELY(device->devType() == QInternal::CustomRaster)) {
            auto rt = static_cast<WImageRenderTarget*>(device);
            sourceImage = rt->operator const QImage &();
        } else if (device->devType() == QInternal::Image) {
            sourceImage = *static_cast<QImage*>(device);
        } else if (device->devType() == QInternal::Pixmap) {
            sourcePixmap = *static_cast<QPixmap*>(device);
        } else {
            return;
        }

        const QImage::Format format = sourceImage.isNull()
            ? QImage::Format_RGB30
            : sourceImage.format();
        if (!image || image->size() != pixelSize || image->format() != format)
            image = std::make_unique<QImage>(pixelSize, format);

        painter.begin(image.get());
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        auto transform = matrix.toTransform().inverted();
        QTransform resetPos;
        resetPos.translate((dpr - 1) * transform.dx(),
                           (dpr - 1) * transform.dy());
        painter.setTransform(transform * resetPos);

        // TODO: copy damage area from the previous frame
        if (Q_UNLIKELY(sourceImage.isNull())) {
            painter.drawPixmap(sourcePixmap.rect(), sourcePixmap, sourcePixmap.rect());
        } else {
            painter.drawImage(sourceImage.rect(), sourceImage, sourceImage.rect());
        }

        painter.end();

        texture()->setImage(*image);
        // Ensuse always render on software renderer
        texture()->setHasAlphaChannel(true);
        doNotifyTextureChanged();
    }

private:
    inline QSGPlainTexture *texture() const {
        return static_cast<QSGPlainTexture*>(m_texture.get());
    }

    void reset(bool notifyTexture = true) {
        if (!texture()->image().isNull() && notifyTexture)
            doNotifyTextureChanged();
        texture()->setTexture(nullptr);
        image.reset();
    }

    void destroy() {
        reset(false);
    }

    friend class WRenderBufferNode;
    std::unique_ptr<QImage> image;
    QPainter painter;
};

WRenderBufferNode *WRenderBufferNode::createSoftwareNode(QQuickItem *item)
{
    auto node = new SoftwareNode(item);
    return node;
}

QRectF WRenderBufferNode::rect() const
{
    if (!m_item)
        return QRectF();
    return QRectF(0, 0, m_item->width(), m_item->height());
}

WRenderBufferNode::RenderingFlags WRenderBufferNode::flags() const
{
    return BoundedRectRendering | DepthAwareRendering;
}

void WRenderBufferNode::resize(const QSizeF &size)
{
    if (m_size == size)
        return;
    m_size = size;
    m_rect = QRectF(QPointF(0, 0), m_size);
    // The damage graph derives this blitter's backdrop bounds from the node
    // geometry; without a geometry mark it keeps the previous size and the
    // area added by a resize is never repainted.
    markDirty(DirtyGeometry);
}

void WRenderBufferNode::setDamageExpansion(const QMargins &margins)
{
    const QMargins clamped(qMax(0, margins.left()), qMax(0, margins.top()),
                           qMax(0, margins.right()), qMax(0, margins.bottom()));
    if (m_damageExpansion == clamped)
        return;
    m_damageExpansion = clamped;
    markDirty(DirtyGeometry);
}

void WRenderBufferNode::setDamageExpansion(int px)
{
    setDamageExpansion(QMargins(px, px, px, px));
}

void WRenderBufferNode::setVulkanBlurParams(const WVulkanBlurParams &params)
{
    if (m_vulkanBlurParams == params)
        return;
    m_vulkanBlurParams = params;
    markDirty(DirtyMaterial);
}

void WRenderBufferNode::setContentItem(QQuickItem *item)
{
    if (m_content == item)
        return;
    m_content = item;
    markDirty(DirtyMaterial);
}

bool WRenderBufferNode::contentHasClip() const
{
    const auto *root = m_content ? WQmlHelper::getRootNode(m_content) : nullptr;
    if (!root)
        return false;
    // Check the actual nodes, including clips supplied by custom items.
    // Do not descend into a blocked layer which renders to its own target.
    for (const QSGNode *node = root->firstChild(); node; ) {
        if (!node->isSubtreeBlocked()) {
            if (node->type() == QSGNode::ClipNodeType)
                return true;
            if (node->firstChild()) {
                node = node->firstChild();
                continue;
            }
        }
        while (node != root && !node->nextSibling())
            node = node->parent();
        if (node == root)
            break;
        node = node->nextSibling();
    }
    return false;
}

void WRenderBufferNode::setTextureChangedCallback(TextureChangedNotifer callback, void *data,
                                                  QObject *context)
{
    m_renderCallback = callback;
    m_callbackData = data;
    m_callbackContext = context;
}

WOutputRenderWindow *WRenderBufferNode::renderWindow() const
{
    Q_ASSERT(m_item);
    auto rw = qobject_cast<WOutputRenderWindow*>(m_item->window());
    Q_ASSERT(rw);
    return rw;
}

qreal WRenderBufferNode::effectiveDevicePixelRatio() const
{
    auto window = renderWindow();
    auto renderer = window->currentRenderer();
    if (!renderer)
        return window->effectiveDevicePixelRatio();
    auto sgRenderer = renderer->renderer();
    if (!sgRenderer || sgRenderer->renderTarget().rt != renderTarget())
        return window->effectiveDevicePixelRatio();

    return renderer->devicePixelRatio();
}

QString WRenderBufferNode::debugLabel() const
{
    if (!m_item)
        return QStringLiteral("(no item)");

    static const QSet<QString> kGeneric{
        QStringLiteral("blitter"),
        QStringLiteral("root"),
        QStringLiteral("content"),
        QStringLiteral("contentLoader"),
        QStringLiteral("background"),
        QStringLiteral("parent"),
    };

    QStringList names;
    for (QQuickItem *it = m_item; it; it = it->parentItem()) {
        if (QQmlContext *ctx = qmlContext(it)) {
            const QString id = ctx->nameForObject(it);
            if (!id.isEmpty() && !kGeneric.contains(id) && !names.contains(id))
                names.append(id);
        }
        const QString objName = it->objectName();
        if (!objName.isEmpty() && !kGeneric.contains(objName) && !names.contains(objName))
            names.append(objName);
        if (names.size() >= 4)
            break;
    }

    QString type = QString::fromUtf8(m_item->metaObject()->className());
    const int qmlType = type.indexOf(QLatin1String("_QMLTYPE_"));
    if (qmlType > 0)
        type.truncate(qmlType);
    const int qmlId = type.indexOf(QLatin1String("_QML_"));
    if (qmlId > 0)
        type.truncate(qmlId);

    const QString size = QStringLiteral("%1x%2")
                                 .arg(qRound(m_item->width()))
                                 .arg(qRound(m_item->height()));
    if (names.isEmpty())
        return type + QLatin1Char(' ') + size;
    return names.join(QLatin1Char('/')) + QLatin1Char(' ') + type + QLatin1Char(' ') + size;
}

void WRenderBufferNode::destroyWindowDataManagers(QQuickWindow *window)
{
    if (!window)
        return;

    // DataManagerBase has no Q_OBJECT. Copy the list: delete mutates children().
    const QObjectList children = window->children();
    for (QObject *child : children) {
        if (dynamic_cast<DataManagerBase*>(child))
            delete child;
    }
}

static QMutex s_liveNodesMutex;
static QList<WRenderBufferNode *> s_liveNodes;

QList<WRenderBufferNode *> WRenderBufferNode::liveNodes()
{
    QMutexLocker locker(&s_liveNodesMutex);
    return s_liveNodes;
}

static bool itemIsInside(QQuickItem *item, QQuickItem *root)
{
    for (auto *it = item; it; it = it->parentItem()) {
        if (it == root)
            return true;
    }
    return false;
}

static QJsonArray scissorsToJson(const QVector<QRect> &scissors)
{
    QJsonArray array;
    for (const QRect &r : scissors)
        array.append(QJsonArray{r.x(), r.y(), r.width(), r.height()});
    return array;
}

int WRenderBufferNode::dumpTextures(QQuickWindow *window, const QString &dir,
                                    QQuickItem *rootItem)
{
    auto *rw = qobject_cast<WOutputRenderWindow *>(window);
    if (!rw || dir.isEmpty() || !QDir().mkpath(dir))
        return 0;

    // Render thread only: the nodes live on the scene-graph thread and their
    // textures are backed by dmabuf buffers that need the renderer's context.
    const auto nodes = liveNodes();
    QFile json(QDir(dir).filePath(QStringLiteral("nodes.jsonl")));
    if (!json.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
        return 0;

    int index = 0;
    int dumped = 0;
    for (auto *node : nodes) {
        if (!node)
            continue;
        if (rootItem && !itemIsInside(node->debugItem(), rootItem))
            continue;
        const auto info = node->copyInfo();
        const QString label = node->debugLabel();
        QString file;
        if (auto *buffer = node->debugBuffer()) {
            QString name = label;
            name.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]+")),
                         QStringLiteral("_"));
            file = QStringLiteral("%1-%2.png").arg(index, 3, 10, QLatin1Char('0')).arg(name);
            const auto result = WBufferDumper::dumpBufferToFile(buffer, rw->renderer(),
                                                                QDir(dir).filePath(file));
            if (result != WBufferDumper::DumpResult::Success)
                file.clear();
        }
        const QJsonObject object {
            {QStringLiteral("index"), index},
            {QStringLiteral("label"), label},
            {QStringLiteral("file"), file},
            {QStringLiteral("rendered"), info.valid},
            {QStringLiteral("hasEffectContent"), info.hasContent},
            {QStringLiteral("scenePos"), QJsonArray{info.scenePos.x(), info.scenePos.y()}},
            {QStringLiteral("itemSize"), QJsonArray{info.itemSize.width(), info.itemSize.height()}},
            {QStringLiteral("devicePixelRatio"), info.devicePixelRatio},
            {QStringLiteral("textureSize"), QJsonArray{info.textureSize.width(), info.textureSize.height()}},
            {QStringLiteral("targetSize"), QJsonArray{info.targetSize.width(), info.targetSize.height()}},
            {QStringLiteral("copyRect"), QJsonArray{info.copyRect.x(), info.copyRect.y(),
                                                    info.copyRect.width(), info.copyRect.height()}},
            {QStringLiteral("sourcePos"), QJsonArray{info.sourcePos.x(), info.sourcePos.y()}},
            {QStringLiteral("damageExpansion"), QJsonArray{info.expansion.left(), info.expansion.top(),
                                                           info.expansion.right(), info.expansion.bottom()}},
            {QStringLiteral("sampleRect"), QJsonArray{info.sampleRect.x(), info.sampleRect.y(),
                                                      info.sampleRect.width(), info.sampleRect.height()}},
            {QStringLiteral("reusedSnapshot"), info.reusedSnapshot},
            {QStringLiteral("scissors"), scissorsToJson(info.scissors)},
        };
        json.write(QJsonDocument(object).toJson(QJsonDocument::Compact));
        json.write("\n");
        ++index;
        if (!file.isEmpty())
            ++dumped;
    }
    return dumped;
}

WRenderBufferNode::WRenderBufferNode(QQuickItem *item, QSGTexture *texture)
    : m_item(item)
    , m_texture(texture)
{
    QMutexLocker locker(&s_liveNodesMutex);
    s_liveNodes.append(this);
}

WRenderBufferNode::~WRenderBufferNode()
{
    QMutexLocker locker(&s_liveNodesMutex);
    s_liveNodes.removeOne(this);
}

WAYLIB_SERVER_END_NAMESPACE

#include "wrenderbuffernode.moc"
