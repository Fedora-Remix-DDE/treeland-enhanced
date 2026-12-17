// Copyright (C) 2023-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "woutputrenderwindow.h"
#include <chrono>
#include <cstdlib>
#include "woutput.h"
#include "woutputhelper.h"
#include "wrenderhelper.h"
#include "wbackend.h"
#include "wcursor.h"
#include "woutputviewport.h"
#include "woutputviewport_p.h"
#include "wqmlhelper_p.h"
#include "woutputlayer.h"
#include "wpresentation.h"
#include "wquickcursor.h"
#include "wsgtextureprovider.h"
#include "wsurface.h"
#include "wbufferrenderer_p.h"
#include "private/wcursorbufferrenderer_p.h"
#include "private/woutputbufferrenderer_p.h"
#include "wquicktextureproxy.h"
#include "wpointer.h"
#include "wscoplistener.h"
#include "weventjunkman.h"
#include "winputdevice.h"
#include "wseat.h"
#include "wayliblogging.h"
#include "wsgcontext_p.h"
#include "private/wregionhighlightitem_p.h"
#include "scenegraph/wsgdamagelog_p.h"
#include "wsgdamagenode_p.h"
#include "wsgdamagetracker_p.h"
#include "wrenderbuffernode_p.h"
#include "wsgbatchrenderer_p.h"
#include "private/wprivateaccessor_p.h"
#include "utils/private/wvulkantrace_p.h"

#include "platformplugin/qwlrootsintegration.h"
#include "platformplugin/qwlrootscreen.h"
#include "platformplugin/qwlrootswindow.h"
#include "platformplugin/types.h"

#include <wlr_all.h>
#include <wayland-protocols/presentation-time-enum.h>

#include <QAnimationDriver>
#include <QOffscreenSurface>
#include <QSharedPointer>
#include <QQuickRenderControl>
#include <QOpenGLFunctions>
#include <QSGSimpleRectNode>
#include <QRunnable>
#include <QScopedValueRollback>
#include <QTimer>
#include <algorithm>
#include <memory>
#include <vector>

#include <private/qsgrenderer_p.h>
#include <private/qsgsoftwarerenderer_p.h>
#include <private/qquickanimatorcontroller_p.h>
#include <private/qquickwindow_p.h>
#include <private/qquickrendercontrol_p.h>
#include <private/qrhi_p.h>
#include <private/qsgrhisupport_p.h>
#include <private/qquicktranslate_p.h>
#include <private/qquickitem_p.h>
#include <private/qsgabstractrenderer_p.h>
#include <private/qpainter_p.h>
#include <private/qquickrectangle_p.h>

#include <drm_fourcc.h>
#include <limits>

using QQuickAnimCtrl_AnimRoots_t = QHash<QAbstractAnimationJob *, QSharedPointer<QAbstractAnimationJob>>;
W_DECLARE_PRIVATE_MEMBER(QQuickAnimCtrl_m_animationRoots_tag, QQuickAnimatorController, m_animationRoots, QQuickAnimCtrl_AnimRoots_t);

using QQuickAnimCtrl_RunningAnimators_t = QSet<QQuickAnimatorJob *>;
W_DECLARE_PRIVATE_MEMBER(QQuickAnimCtrl_m_runningAnimators_tag, QQuickAnimatorController, m_runningAnimators, QQuickAnimCtrl_RunningAnimators_t);

W_DECLARE_PRIVATE_MEMBER(QQuickAnimCtrl_m_window_tag, QQuickAnimatorController, m_window, QQuickWindow*);

WAYLIB_SERVER_BEGIN_NAMESPACE

static thread_local WOutputRenderWindow *s_vulkanRenderWindow = nullptr;

namespace {
struct ClientBufferUnlocker {
    void operator()(wlr_buffer *buffer) const {
        if (!buffer)
            return;
        if (auto *client = wlr_client_buffer_get(buffer)) {
            Q_ASSERT(client->n_ignore_locks > 0);
            client->n_ignore_locks--;
        }
        wlr_buffer_unlock(buffer);
    }
};
}

WOutputRenderWindow *activeVulkanRenderWindow()
{
    return s_vulkanRenderWindow;
}

// Call it before any wlroots render to clean up the GL state in Qt.
// If you don't do this, there will be tearing, flickering and other graphics problems
inline static void resetGlState()
{
#ifndef QT_NO_OPENGL
    // Clear OpenGL state for wlroots, the states is set by Qt, But it is will
    // effect to wlroots's gles renderer.
    if (WRenderHelper::getGraphicsApi() == QSGRendererInterface::OpenGL) {
        // If not reset, you will get a warning from Mesa(enable MESA_DEBUG):
        // Mesa: warning: Received negative int32 vertex buffer offset. (driver limitation)
        glBindBuffer(GL_ARRAY_BUFFER, GL_NONE);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, GL_NONE);
        glDisable(GL_DEPTH_TEST);
    }
#endif
}

class Q_DECL_HIDDEN BufferRendererProxy : public WQuickTextureProxy
{
public:
    BufferRendererProxy(QQuickItem *parent = nullptr)
        : WQuickTextureProxy(parent) {}

    inline WBufferRenderer *renderer() const {
        auto r = qobject_cast<WBufferRenderer*>(sourceItem());
        if (sourceItem())
            Q_ASSERT(r);
        return r;
    }

    void setRenderer(WBufferRenderer *renderer) {
        auto oldRenderer = this->renderer();
        if (oldRenderer == renderer)
            return;
        if (oldRenderer)
            oldRenderer->unlockCacheBuffer(this);
        if (renderer)
            renderer->lockCacheBuffer(this);
        setSourceItem(renderer);
    }

private:
    using WQuickTextureProxy::setSourceItem;
};

class OutputLayer;
class Q_DECL_HIDDEN OutputHelper : public WOutputHelper
{
    friend class WOutputRenderWindowPrivate;
public:
    struct Q_DECL_HIDDEN LayerData {
        LayerData(OutputLayer *l, wlr_output_layer *layer)
            : layer(l)
            , wlrLayer(layer)
        {

        }
        ~LayerData() {
            if (debugRectangle)
                delete debugRectangle;

            if (renderer)
                renderer->deleteLater();

            if (wlrLayer) {
                wlr_output_layer_destroy(wlrLayer);
                wlrLayer = nullptr;
            }
        }

        OutputLayer *layer;
        wlr_output_layer * wlrLayer;
        QPointer<WOutputBufferRenderer> renderer;

        QRectF mapRect;
        QRectF noClipMapRect;
        QRect mapToOutput;
        QSize pixelSize;
        QMatrix4x4 renderMatrix;
        qreal dpr = 1.0;
        std::shared_ptr<WSGViewport> viewport = std::make_shared<WSGViewport>();
        QPointer<QQuickItem> debugRectangle;

        inline void clearCachedGeometry() {
            mapRect = QRectF();
            noClipMapRect = QRectF();
            mapToOutput = {};
        }

        // for proxy
        LayerData *mapFromLayer = nullptr; // check mapFrom before use
        QPointer<OutputHelper> mapFrom;
        QPointer<QQuickItem> mapTo;
    };

    OutputHelper(WOutputViewport *output, WOutputRenderWindow *parent)
        : WOutputHelper(output->output(), parent)
        , m_output(output)
    {

    }

    ~OutputHelper()
    {
        if (!m_layerProxys.isEmpty() || m_output || m_layerCompositor || m_layerPorxyContainer
                || m_cursorRenderer || m_cursorLayerProxy || m_highlight)
            qFatal("Before destroying OutputHelper, ensure call invalidate method.");
    }

    inline void init() {
        // TODO: pre update scale after WOutputHelper::setScale
        QObject::connect(outputViewport()->output(), &WOutput::scaleChanged, this, &OutputHelper::updateSceneDPR);
        QObject::connect(outputViewport()->output(), &WOutput::forceSoftwareCursorChanged,
                         this, &OutputHelper::update);
        QObject::connect(outputViewport()->output(), &WOutput::enabledChanged, this, &OutputHelper::updateSceneDPR);
        if (WRenderHelper::isVulkanRenderer(output()->renderer))
            m_present.init(&output()->events.present, this, &OutputHelper::present);
        updateHighlightItem();
    }

    inline wlr_output *output() const {
        auto *nativeOutput = WOutputHelper::output();
        return nativeOutput ? nativeOutput->handle() : nullptr;
    }

    inline WOutputRenderWindow *renderWindow() const {
        return static_cast<WOutputRenderWindow*>(parent());
    }
    inline WOutputRenderWindowPrivate *renderWindowD() const;

    inline WOutputViewport *outputViewport() const {
        return m_output;
    }

    inline WOutputBufferRenderer *bufferRenderer() const {
        return WOutputViewportPrivate::get(m_output)->bufferRenderer;
    }

    inline const QList<LayerData*> &layers() const {
        return m_layers;
    }

    inline void invalidate() {
        flushPendingFrameDone();
        m_present.disconnect();
        m_feedback.clear();
        m_pendingCursor.reset();
        delete m_highlight;
        m_highlight = nullptr;
        clearCursor();
        WOutputHelper::invalidate();
        m_output = nullptr;
        cleanLayerCompositor();
        cleanCursorRender();
        qDeleteAll(m_layers);
    }

    inline qreal devicePixelRatio() const {
        return m_output->devicePixelRatio();
    }

    void updateSceneDPR();

    int indexOfLayer(OutputLayer *layer) const;
    LayerData *getLayer(OutputLayer *layer) const;
    bool attachLayer(OutputLayer *layer);
    void detachLayer(OutputLayer *layer);
    void sortLayers();
    void cleanLayerCompositor();
    void cleanCursorRender();
    void updateHighlightItem();

    wlr_buffer *render(WSwapchainBufferRenderer *renderer, uint32_t format,
                       WSwapchainBufferRenderer::RenderFlags flags = {},
                       WGlobal::ColorLoadPolicy mode = WGlobal::ColorLoadPolicy::DontCare);
    // Feeds the settled cycle flush to the damage highlight overlay. Call
    // after the output renderer's endRender(). Flush is pure scene damage;
    // the render region additionally covers buffer-age repaints, which did
    // not change and must not light up.
    inline void addHighlightFrame(WBufferRenderer *renderer) {
        if (m_highlight) {
            WSGDamageLog::debug() << "highlight: add frame"
                                  << WSGDamageLog::describe(renderer->lastFlushRegion().region,
                                                            renderer->lastFlushRegion().isFull)
                                  << WSGDamageLog::describe(renderer->lastRenderRegion().region,
                                                            renderer->lastRenderRegion().isFull);

            m_highlight->addFrame(renderer->lastFlushRegion(),
                                  renderer->lastRenderRegion());
        }
    }
    static bool visualizeLayers() {
        static bool on = qEnvironmentVariableIsSet("WAYLIB_VISUALIZE_LAYERS");
        return on;
    }

    bool isDirty() const;
    void inspectDirty();
    void markFullDamage();
    void update();

    bool ensureLayerRenderer(LayerData *layer);
    bool updateLayerGeometry(LayerData *layer);
    wlr_buffer *renderLayer(LayerData *layer, bool *dontEndRenderAndReturnNeedsEndRender);

    WOutputBufferRenderer *afterRender(bool forceRender);
    WOutputBufferRenderer *compositeLayers(const QList<LayerData*> layers,
                                           bool forceRender);
    bool commit(WOutputBufferRenderer *renderer);
    wlr_buffer *renderCursorBuffer(const LayerData *layer, const QSize &pixelSize);
    bool tryToHardwareCursor(const LayerData *layer);
    bool tryFastVulkanHardwareCursor(const LayerData *layer);
    bool moveHardwareCursor(WQuickCursor *cursor);
    bool flushHardwareCursor();
    void present(wlr_output_event_present *event);
    void frame();
    bool deferFrameDone(WSurface *surface);
    void flushPendingFrameDone();

    void invalidateVulkanCursorCache()
    {
        m_vulkanCursorPlaneValid = false;
        m_vulkanCursorSourceBuffer = nullptr;
        m_vulkanCursorSourceRenderer = nullptr;
        m_vulkanCursorPixelSize = {};
        m_vulkanCursorAppliedBuffer = nullptr;
        m_vulkanCursorTransform = WL_OUTPUT_TRANSFORM_NORMAL;
        m_vulkanCursorOutputSize = {};
        m_vulkanCursorDpr = 1.0;
        m_vulkanPendingSourceBuffer = nullptr;
        m_vulkanPendingSourceRenderer = nullptr;
        m_vulkanPendingPixelSize = {};
        m_vulkanPendingTransform = WL_OUTPUT_TRANSFORM_NORMAL;
        m_vulkanPendingOutputSize = {};
        m_vulkanPendingDpr = 1.0;
    }

    WOutputViewport *m_output = nullptr;
    QPointer<WRegionHighlightItem> m_highlight;
    std::shared_ptr<WSGViewport> m_cursorViewport = std::make_shared<WSGViewport>();
    QList<LayerData*> m_layers;
    QPointer<WCursorBufferRenderer> m_cursorRenderer;
    BufferRendererProxy *m_cursorLayerProxy = nullptr;
    WPointer<wlr_output> m_cursorOutput;
    wlr_output_cursor *m_planeCursor = nullptr;
    const LayerData *m_cursorLayer = nullptr;
    void clearCursor();
    void setCursorFrontBuffer(wlr_buffer *buffer);
    bool m_cursorCommitPending = false;
    bool m_cursorCommitFailed = false;
    QPoint m_cursorHotSpot;
    QPoint m_cursorPoint;
    WBufferUnlockPtr m_pendingCursor;
    QPointer<WQuickCursor> m_hardwareCursorSource;
    bool m_vulkanCursorLayerRendered = false;
    bool m_vulkanCursorPlaneValid = false;
    wlr_buffer *m_vulkanCursorSourceBuffer = nullptr;
    QPointer<WOutputBufferRenderer> m_vulkanCursorSourceRenderer;
    QSize m_vulkanCursorPixelSize;
    wlr_buffer *m_vulkanCursorAppliedBuffer = nullptr;
    enum wl_output_transform m_vulkanCursorTransform = WL_OUTPUT_TRANSFORM_NORMAL;
    QSize m_vulkanCursorOutputSize;
    qreal m_vulkanCursorDpr = 1.0;
    wlr_buffer *m_vulkanPendingSourceBuffer = nullptr;
    QPointer<WOutputBufferRenderer> m_vulkanPendingSourceRenderer;
    QSize m_vulkanPendingPixelSize;
    enum wl_output_transform m_vulkanPendingTransform = WL_OUTPUT_TRANSFORM_NORMAL;
    QSize m_vulkanPendingOutputSize;
    qreal m_vulkanPendingDpr = 1.0;
    WScopedListener m_present;
    QHash<quint32, QList<std::shared_ptr<wlr_presentation_feedback>>> m_feedback;
    // Vulkan surface frame callbacks wait for the DRM page flip/frame event
    // instead of completing at commit submission time.
    QHash<quint32, QList<QPointer<WSurface>>> m_pendingFrameDone;
    quint32 m_lastAcceptedSequence = 0;
    quint32 m_lastPresentSequence = 0;
    bool m_lastPresentValid = false;
    struct timespec m_lastPresentWhen = {};
    // The layer changes in the main scene
    uint layerStateDirty:1 = false;
    bool softwareCursorLocked = false;
    // A rendered buffer was not committed: the next commit must present a
    // buffer with full damage so the backend cannot rely on partial damage
    // that was computed for a frame the output never received.
    uint needsFullCommit:1 = false;
    // maybe animator is running, so needs inspect scene
    uint sceneNeedsInspectWhenFrame : 1 = false;

    // for compositeLayers: own WSGViewport, not shared with the output renderer
    QPointer<WOutputBufferRenderer> m_layerCompositor;
    std::shared_ptr<WSGViewport> m_layerCompositorViewport = std::make_shared<WSGViewport>();
    QPointer<QQuickItem> m_layerPorxyContainer;
    QList<QPointer<BufferRendererProxy>> m_layerProxys;
};

class Q_DECL_HIDDEN OutputLayer
{
    friend class OutputHelper;
public:
    OutputLayer(WOutputLayer *layer)
        : layer(layer) {}

    inline QList<WOutputViewport*> &outputs() {
        return m_outputs;
    }
    inline void beforeRender(WOutputRenderWindow *window) {
        setEnabled(!window->disableLayers() || layer->force());
        state = Normal;
    }
    inline void setEnabled(bool enable) {
        if (enabled == enable)
            return;
        enabled = enable;
        layer->setAccepted(enabled);
    }
    inline bool isEnabled() const {
        return enabled && layer->parent()->isVisible();
    }
    inline bool tryAccept() const {
        return state != Rejected;
    }
    inline bool accept(WOutputViewport *output, bool isHardware) {
        if (state == Rejected)
            return false;
        state = Accepted;
        if (!layer->isAccepted()) {
            layer->setAccepted(true);
            qCInfo(lcWlRenderer) << "Layer" << layer->parent() << "is accepted("
                                << (isHardware ? "hardware" : "software") << ") on"
                                << output;
        }

        if (layer->setInHardware(output, isHardware)) {
            WOutputViewportPrivate::get(output)->notifyHardwareLayersChanged();
        }

        return true;
    }
    inline bool tryReject() const {
        return state != Accepted;
    }
    inline bool reject(WOutputViewport *output) {
        if (state == Accepted)
            return false;
        state = Rejected;
        if (layer->isAccepted()) {
            layer->setAccepted(false);
            qCInfo(lcWlRenderer) << "Layer" << layer->parent() << "is rejected on" << output;
        }

        if (layer->setInHardware(output, false)) {
            WOutputViewportPrivate::get(output)->notifyHardwareLayersChanged();
        }

        return true;
    }
    inline void reset() {
        layer->setAccepted(true);
    }
    inline bool needsComposite() const {
        if (state != Normal)
            Q_ASSERT(layer->isAccepted() == (state == Accepted));
        if (!enabled)
            Q_ASSERT(layer->isAccepted());
        return layer->isAccepted();
    }
    inline bool forceLayer() const {
        return layer->force();
    }
    inline bool keepLayer() const {
        return layer->keepLayer();
    }

private:
    friend class WOutputRenderWindow;
    friend class WOutputRenderWindowPrivate;
    WOutputLayer *layer;
    bool enabled = true;

    enum State {
        Normal,
        Accepted,
        Rejected,
    };

    State state = Normal;
    QList<WOutputViewport*> m_outputs;
};

class Q_DECL_HIDDEN RenderControl : public QQuickRenderControl
{
public:
    RenderControl() = default;

    bool beginFrameChecked(bool fence = false)
    {
        beginFrame();
        auto *d = QQuickRenderControlPrivate::get(this);
        if (d->frameStatus != QQuickRenderControlPrivate::RecordingFrame)
            return false;
        // Scene inspection syncs in a separate offscreen frame. Qt Quick layers
        // and grab jobs must use this frame's command buffer even without sync().
        auto *wd = QQuickWindowPrivate::get(d->window);
        wd->context->prepareSync(d->window->effectiveDevicePixelRatio(), commandBuffer(),
                                 d->window->graphicsConfiguration());
        if (d->rhi->backend() == QRhi::Vulkan) {
            WRenderHelper::beginVulkanFrame(d->rhi);
            if (fence)
                WRenderHelper::beginVulkanFrameFence(d->rhi);
        }
        return true;
    }

    bool endFrameChecked(bool fence = false)
    {
        auto *d = QQuickRenderControlPrivate::get(this);
        auto *wd = QQuickWindowPrivate::get(d->window);
        wd->context->endNextFrame(wd->renderer);
        const bool vulkan = d->rhi->backend() == QRhi::Vulkan;
        const bool exportFence = vulkan && fence && WRenderHelper::prepareVulkanFrameFenceSubmit(d->rhi);
        const auto result = d->rhi->endOffscreenFrame();
        if (vulkan)
            WRenderHelper::endVulkanFrame(d->rhi);
        if (exportFence && result == QRhi::FrameOpSuccess)
            WRenderHelper::importVulkanFrameFence(d->rhi);
        d->frameStatus = QQuickRenderControlPrivate::NotRecordingFrame;
        Q_EMIT d->window->afterFrameEnd();
        return result == QRhi::FrameOpSuccess;
    }

    QWindow *renderWindow(QPoint *) override {
        return m_renderWindow;
    }

    QWindow *m_renderWindow = nullptr;
};

class Q_DECL_HIDDEN WOutputRenderWindowPrivate : public QQuickWindowPrivate
{
public:
    WOutputRenderWindowPrivate(WOutputRenderWindow *)
        : QQuickWindowPrivate()
        , listenerOwner(std::make_unique<WListenerOwner>())
    {

    }
    ~WOutputRenderWindowPrivate() {
        if (animationDriver)
            animationDriver->uninstall();
        qDeleteAll(layers);
    }

    static inline WOutputRenderWindowPrivate *get(WOutputRenderWindow *qq) {
        return qq->d_func();
    }

    int indexOfOutputHelper(const WOutputViewport *output) const;
    inline OutputHelper *getOutputHelper(const WOutputViewport *output) const {
        int index = indexOfOutputHelper(output);
        if (index < 0)
            return nullptr;
        return outputs.at(index);
    }

    int indexOfOutputLayer(const WOutputLayer *layer) const;
    inline OutputLayer *getOutputLayer(WOutputLayer *layer) const {
        int index = indexOfOutputLayer(layer);
        if (index < 0)
            return nullptr;
        return layers.at(index);
    }
    inline OutputLayer *ensureOutputLayer(WOutputLayer *layer) {
        if (auto l = getOutputLayer(layer))
            return l;
        layers.append(new OutputLayer(layer));
        return layers.last();
    }
    inline bool containsOutput(WOutput *o) const {
        for (auto output : std::as_const(outputs)) {
            if (output->outputViewport()->output() == o)
                return true;
        }
        return false;
    }

    inline RenderControl *rc() const {
        return static_cast<RenderControl*>(q_func()->renderControl());
    }

    inline bool isInitialized() const {
        return rc()->m_renderWindow;
    }

    inline void setSceneDevicePixelRatio(qreal ratio) {
        static_cast<QWlrootsRenderWindow*>(platformWindow)->setDevicePixelRatio(ratio);
    }

    QSGRendererInterface::GraphicsApi graphicsApi() const;
    void init();
    void init(OutputHelper *helper);
    bool initRCWithRhi();
    void updateSceneDPR();
    void sortOutputs();

    void requestInspectScene();
    void requestRenderJobs();
    void inspectSceneAndScheduleFrames(OutputHelper *currentFrameOutput = nullptr);
    void render(OutputHelper *helper, bool doCommit);
    void doRender(OutputHelper *helper, bool doCommit, bool forceRender = false);
    bool releaseSamples(const QList<wlr_texture *> &textures);
    bool releaseClientSamples();

    inline void pushRenderer(WBufferRenderer *renderer) {
        rendererList.push(renderer);
    }

    QPointer<WBufferRenderer> softwareSceneTarget;

    Q_DECLARE_PUBLIC(WOutputRenderWindow)

    enum class InspectSceneStage {
        EndInspect,
        RequestPosted,
        BeginInspect,
        BeforePolishItems,
        AfterPolishItems,
        BeforeSync,
        AfterSync,
    };

    InspectSceneStage inspectSceneStage = InspectSceneStage::EndInspect;
    // Drive flags. Packed; do not take addresses.
    uint componentCompleted : 1 = true;   // QML componentComplete has run
    uint inRendering : 1 = false;         // inside doRender
    uint pendingSceneInspectRequestAfterRender : 1 = false; // a sync request is waiting
    uint sceneGraphNeedsSync : 1 = false; // sceneChanged changed; next inspect must sync
    uint animatorRunning : 1 = false;       // QQuickAnimatorController has running animators
    uint renderEnabled : 1 = true;        // doRender/inspect no-op while false
    uint disableLayers : 1 = false;       // skip output layers unless a layer forces itself
    uint renderJobsRequested : 1 = false;

    WPointer<wlr_renderer> m_renderer;
    WPointer<wlr_allocator> m_allocator;

    QList<OutputHelper*> outputs;
    QList<OutputLayer*> layers;

    WOutputRenderWindow::DamageVisual damageVisual = WOutputRenderWindow::DamageVisual::Off;

    QOpenGLContext *glContext = nullptr;
#ifdef ENABLE_VULKAN_RENDER
    QScopedPointer<QVulkanInstance> vkInstance;
#endif

    QStack<WBufferRenderer*> rendererList;
    QList<wlr_texture *> passSamples;
    QHash<wlr_texture *, std::shared_ptr<wlr_buffer>> clientSamples;
    QPointer<WPresentation> presentation;
    QPointer<WOutput> presentationOutput;
    QList<QPointer<WSurface>> paintedSurfaces;
    bool collectClientSamples = false;
    bool frameFailed = false;
    bool synchronizationFailed = false;
    bool captureNeedsCompletion = false;
    bool stageQueueVerified = false;
    bool stageBatchDisabled = false;
    bool scanoutFenceDisabled = false;
    int beginFailures = 0;

    QScopedPointer<QAnimationDriver> animationDriver;

    // Owner token for per-output frame/needs_frame listeners registered on
    // WOutput via WObject::listeners(). ~WListenerOwner/teardown() detaches
    // them; reset early from ~WOutputRenderWindow.
    std::unique_ptr<WListenerOwner> listenerOwner;
};

WOutputRenderWindowPrivate *OutputHelper::renderWindowD() const
{
    return WOutputRenderWindowPrivate::get(renderWindow());
}

bool WOutputRenderWindowPrivate::releaseSamples(const QList<wlr_texture *> &textures)
{
    if (textures.isEmpty())
        return true;

    const bool batched = WRenderHelper::beginTextureBarrierBatch(m_renderer, true);
    bool ok = true;
    for (auto *texture : textures) {
        const bool released = WRenderHelper::finishTextureSampling(rc(), m_renderer, texture,
                                                                    "scenegraph-sample");
        ok = released && ok;
    }
    if (batched)
        ok = WRenderHelper::flushTextureBarrierBatch(rc(), m_renderer, "scenegraph-sample") && ok;
    synchronizationFailed |= !ok;
    return ok;
}

bool WOutputRenderWindowPrivate::releaseClientSamples()
{
    const bool ok = releaseSamples(clientSamples.keys());
    clientSamples.clear();
    return ok;
}

qsizetype WOutputRenderWindow::textureSamplingCheckpoint() const
{
    Q_D(const WOutputRenderWindow);
    return d->passSamples.size();
}

bool WOutputRenderWindow::prepareTextureSampling(const QList<WSGTextureProvider *> &providers,
                                                  QRhiTexture *target, bool unknownSamples)
{
    Q_D(WOutputRenderWindow);
    const auto samples = unknownSamples ? WSGTextureProvider::providersForWindow(this) : providers;
    if (samples.isEmpty())
        return true;
    const auto *targetBuffer = target ? WRenderHelper::lookupBuffer(target) : nullptr;
    const bool batched = WRenderHelper::beginTextureBarrierBatch(d->m_renderer, false);
    bool ok = true;
    for (auto *provider : samples) {
        if (!provider || provider->window() != this || !provider->hasTexture())
            continue;
        // hasTexture() and texture() are virtual and WSGTextureProxyProvider
        // forwards both to its proxy; re-check the effective texture here so a
        // proxy that has no texture yet can never produce a null dereference
        // in the render thread (observed crash in prepareTextureSampling).
        auto *qtTexture = provider->texture();
        if (!qtTexture)
            continue;
        auto *rhiTexture = qtTexture->rhiTexture();
        if (!rhiTexture)
            continue;
        auto *buffer = provider->wlrBuffer();
        if (target && (rhiTexture == target
                       || (targetBuffer && (buffer == targetBuffer
                                            || WRenderHelper::lookupBuffer(rhiTexture) == targetBuffer)))) {
            // A conservative lookup can see the destination's own provider
            // (for example the output renderer's cached buffer provider), so
            // matching the render target alone is not a feedback loop. Only
            // fail when the material actually sampled this provider in this
            // pass. Failing on unknownSamples as well would abandon every
            // output pass that contains a custom QSGRenderNode and blank the
            // whole scene.
            if (providers.contains(provider))
                ok = false;
            continue;
        }
        auto *texture = provider->qwTexture();
        if (!texture)
            continue;
        if (d->clientSamples.contains(texture) || d->passSamples.contains(texture))
            continue;
        if (!WRenderHelper::prepareTextureForSampling(renderControl(), d->m_renderer, texture,
                                                       buffer, "scenegraph-sample")) {
            ok = false;
            break;
        }
        auto *client = d->collectClientSamples && !unknownSamples && buffer
            ? wlr_client_buffer_get(buffer) : nullptr;
        wlr_dmabuf_attributes attributes;
        if (client && client->texture == texture && client->source
            && wlr_buffer_get_dmabuf(client->source, &attributes)) {
            // Only client-owned read-only images can span physical passes.
            // Release them before capture/submit, even when recording fails.
            // Match BufferRef/SurfaceBufferRef accounting: a locked client
            // buffer held across passes must also bump n_ignore_locks.
            wlr_buffer_lock(buffer);
            if (auto *clientBuffer = wlr_client_buffer_get(buffer))
                clientBuffer->n_ignore_locks++;
            d->clientSamples.insert(
                texture,
                std::shared_ptr<wlr_buffer>(buffer, ClientBufferUnlocker{}));
        } else {
            d->passSamples.append(texture);
        }
    }
    if (batched && !WRenderHelper::flushTextureBarrierBatch(renderControl(), d->m_renderer,
                                                           "scenegraph-sample")) {
        d->synchronizationFailed = true;
        ok = false;
    }
    return ok;
}

bool WOutputRenderWindow::finishTextureSampling(qsizetype checkpoint)
{
    Q_D(WOutputRenderWindow);
    if (checkpoint == d->passSamples.size())
        return true;
    auto textures = d->passSamples.sliced(checkpoint);
    d->passSamples.resize(checkpoint);
    return d->releaseSamples(textures);
}

void OutputHelper::updateSceneDPR()
{
    WOutputRenderWindowPrivate::get(renderWindow())->updateSceneDPR();
}

void OutputHelper::updateHighlightItem()
{
    if (!m_output)
        return;

    if (renderWindow()->damageVisual() != WOutputRenderWindow::DamageVisual::Highlight) {
        if (m_highlight) {
            m_highlight->deleteLater();
            m_highlight = nullptr;
        }
        WSGDamageLog::debug() << "highlight: damage visual is"
                              << int(renderWindow()->damageVisual())
                              << "- skipping overlay";
        return;
    }

    if (m_output->offscreen()) {
        WSGDamageLog::debug() << "highlight: output viewport is offscreen - skipping overlay";
        return;
    }

    QQuickItem *host = m_output->parentItem();
    if (!host) {
        WSGDamageLog::debug() << "highlight: no host item - skipping overlay";
        return;
    }

    if (m_highlight) {
        if (m_highlight->parentItem() != host)
            m_highlight->setParentItem(host);
        return;
    }

    m_highlight = new WRegionHighlightItem(m_output, host);
    WSGDamageLog::debug() << "highlight: overlay item created for output"
                          << m_output->output()->name();
}

int OutputHelper::indexOfLayer(OutputLayer *layer) const
{
    for (int i = 0; i < m_layers.count(); ++i)
        if (m_layers.at(i)->layer == layer)
            return i;

    return -1;
}

OutputHelper::LayerData *OutputHelper::getLayer(OutputLayer *layer) const
{
    const auto index = indexOfLayer(layer);
    if (index < 0)
        return nullptr;
    return m_layers.at(index);
}

bool OutputHelper::attachLayer(OutputLayer *layer)
{
    Q_ASSERT(indexOfLayer(layer) < 0);
    // wlr_output will destory this layer on wlr_output destroy
    auto qwlayer = wlr_output_layer_create(output());
    if (!qwlayer)
        return false;
    qwlayer->data = layer->layer;
    m_layers.append(new LayerData(layer, qwlayer));
    layerStateDirty = true;
    connect(layer->layer, &WOutputLayer::zChanged, this, &OutputHelper::sortLayers);
    sortLayers();

    return true;
}

void OutputHelper::detachLayer(OutputLayer *layer)
{
    int index = indexOfLayer(layer);
    Q_ASSERT(index >= 0);
    auto l = m_layers.takeAt(index);
    layerStateDirty = true;
    // A rejected (software) layer was composited into the buffer that is now
    // on the plane. Dropping the layer only changes the output state; the
    // commit re-presents the primary's last buffer (see commit()), and a full
    // repaint is only needed when there is no such buffer to present.
    if (auto *primary = bufferRenderer()) {
        if (!primary->lastBuffer())
            primary->markFullDamage();
    }

    if (m_cursorLayer == l) {
        clearCursor();
        cleanCursorRender();
    }

    delete l;
}

void OutputHelper::sortLayers()
{
    if (m_layers.size() < 2)
        return;

    std::sort(m_layers.begin(), m_layers.end(),
              [] (const LayerData *l1,
                  const LayerData *l2) {
        return l2->layer->layer->z() > l1->layer->layer->z();
    });

    layerStateDirty = true;
}

void OutputHelper::cleanLayerCompositor()
{
    QList<QPointer<BufferRendererProxy>> tmpList;
    tmpList.swap(m_layerProxys);

    for (auto proxy : std::as_const(tmpList)) {
        if (!proxy)
            continue;

        proxy->setRenderer(nullptr);
    }

    if (m_layerCompositor) {
        m_layerCompositor->deleteLater();
        m_layerCompositor = nullptr;
    }

    if (m_layerPorxyContainer) {
        m_layerPorxyContainer->deleteLater();
        m_layerPorxyContainer = nullptr;
    }
}

void OutputHelper::cleanCursorRender()
{
    if (m_cursorRenderer) {
        m_cursorRenderer->deleteLater();
        m_cursorRenderer = nullptr;
        m_cursorLayerProxy = nullptr;
    }
}

wlr_buffer *OutputHelper::render(WSwapchainBufferRenderer *renderer, uint32_t format,
                                 WSwapchainBufferRenderer::RenderFlags flags,
                                 WGlobal::ColorLoadPolicy mode)
{
    renderWindowD()->pushRenderer(renderer);

    if (!renderer->damageIsSettled())
        renderer->settleDamage();

    return renderer->render(format, flags, mode);
}

bool OutputHelper::isDirty() const
{
    if (m_cursorLayer && softwareCursorLocked != (output()->software_cursor_locks > 0))
        return true;

    if (bufferRenderer()->isDirty() || layerStateDirty || needsFullCommit
        || m_cursorCommitPending || extraState() != nullptr)
        return true;

    for (auto *layer : std::as_const(m_layers)) {
        if (layer->renderer && layer->renderer->isDirty())
            return true;
    }

    if (m_cursorRenderer && m_cursorRenderer->isDirty())
        return true;

    return false;
}

static QQuickItem *createVisualRectangle(QQuickItem *target, const QColor &color) {
    auto rectangle = new QQuickRectangle(target);
    rectangle->border()->setColor(color);
    rectangle->border()->setWidth(1);
    rectangle->setColor(Qt::transparent);
    QQuickItemPrivate::get(rectangle)->anchors()->setFill(target);

    return rectangle;
}

static inline QRectF scaleRect(const QRectF &r, qreal xScale, qreal yScale) {
    if (xScale == 1 && yScale == 1)
        return r;
    return QRectF(r.x() * xScale, r.y() * yScale, r.width() * xScale, r.height() * yScale);
}

void OutputHelper::inspectDirty()
{
    auto *primary = bufferRenderer();
    const QSize bufferSize = pendingSize();
    const qreal dpr = devicePixelRatio();
    primary->setPixelSize(bufferSize);
    primary->setDevicePixelRatio(dpr);
    if (auto viewport = primary->viewport().lock()) {
        viewport->setRenderParameters(m_output->renderMatrix(),
                                      m_output->effectiveSourceRect(),
                                      m_output->targetRect());
    }

    primary->settleDamage();

    for (auto *layer : std::as_const(m_layers)) {
        if (!ensureLayerRenderer(layer)) {
            if (layer->renderer)
                layerStateDirty = true;
            continue;
        }

        if (updateLayerGeometry(layer))
            layerStateDirty = true;

        const QRectF sourceRect(layer->mapRect.topLeft() - layer->noClipMapRect.topLeft(),
                                layer->mapRect.size());
        const QRectF targetRect(QPointF(0, 0), layer->mapRect.size());
        layer->renderer->setPixelSize(layer->pixelSize);
        layer->renderer->setDevicePixelRatio(layer->dpr);
        if (auto viewport = layer->renderer->viewport().lock())
            viewport->setRenderParameters(layer->renderMatrix, sourceRect, targetRect);

        layer->renderer->settleDamage();
    }
}

void OutputHelper::markFullDamage()
{
    if (auto *primary = bufferRenderer())
        primary->markFullDamage();

    for (auto *layer : std::as_const(m_layers)) {
        if (layer->renderer)
            layer->renderer->markFullDamage();
    }
}

void OutputHelper::update()
{
    sceneNeedsInspectWhenFrame = true;
    scheduleFrame();
}

bool OutputHelper::ensureLayerRenderer(LayerData *layer)
{
    auto source = layer->layer->layer->parent();
    if (!source->parentItem() || source->window() != renderWindow())
        return false;

    // A frame event renders only its own output, so the source layer may not
    // have rendered after its source shrank to zero. Skip it and drop the
    // cached geometry, which a mirror layer mapping from it would read.
    if (source->size().isEmpty()) {
        layer->clearCachedGeometry();
        return false;
    }

    if (!layer->renderer) {
        layer->renderer = new WOutputBufferRenderer(source);
        if (visualizeLayers()) {
            layer->renderer->setClearColor(Qt::yellow);
            layer->debugRectangle = createVisualRectangle(source, Qt::green);
        }

        layer->renderer->attachViewport(layer->viewport, source, false);
        layer->renderer->setOutput(outputViewport()->output());

        // for the new WBufferRenderer and createVisualRectangle
        renderWindowD()->updateDirtyNodes();
    }

    return true;
}

bool OutputHelper::updateLayerGeometry(LayerData *layer)
{
    auto source = layer->layer->layer->parent();
    bool dirty = false;
    layer->dpr = devicePixelRatio();

    {
        QRectF mapRect, noClipMapRect;
        // matrix function: map source to WOutputViewport
        QMatrix4x4 viewportMatrix;

        const auto layerFlags = layer->layer->layer->flags();
        const bool sizeSensitive = layerFlags & WOutputLayer::SizeSensitive;
        const bool isRef = layer->mapFrom && layer->mapTo;
        if (isRef) {
            viewportMatrix = outputViewport()->mapToViewport(layer->mapTo);
            const auto xScale = layer->mapTo->width() / layer->mapFrom->outputViewport()->width();
            const auto yScale = layer->mapTo->height() / layer->mapFrom->outputViewport()->height();

            // geometry relative the other output buffer
            noClipMapRect = scaleRect(layer->mapFromLayer->noClipMapRect, xScale, yScale);
            if (sizeSensitive) {
                mapRect = scaleRect(layer->mapFromLayer->mapRect, xScale, yScale);
            } else {
                mapRect = noClipMapRect;
            }
        } else {
            viewportMatrix = outputViewport()->mapToViewport(source->parentItem());

            // geometry relative source's parent
            noClipMapRect = QRectF(source->position(), source->size());
            if (layerFlags & WOutputLayer::Cursor) {
                auto *item = qobject_cast<WQuickCursor *>(source);
                if (item && item->directLayerRendering() && item->cursor()) {
                    noClipMapRect.moveTopLeft(source->parentItem()->mapFromGlobal(item->cursor()->position())
                                             - item->hotSpot());
                }
            }
            mapRect = noClipMapRect;
        }

        // matrix function: map source to output buffer
        const auto outputMatrix = viewportMatrix * outputViewport()->sourceRectToTargetRectTransfrom();
        noClipMapRect = outputMatrix.mapRect(noClipMapRect);
        mapRect = outputMatrix.mapRect(mapRect);

        QTransform revertScaleTransform;
        if (!sizeSensitive) {
            const auto scaledPoint1 = viewportMatrix.map(QPointF(0, 0));
            const auto scaledPoint2 = viewportMatrix.map(QPointF(1, 1)) - scaledPoint1;
            const auto xScale = 1.0 / std::abs(scaledPoint2.x());
            const auto yScale = 1.0 / std::abs(scaledPoint2.y());

            if (xScale != 1 || yScale != 1) {
                revertScaleTransform.scale(xScale, yScale);
                noClipMapRect.setSize(revertScaleTransform.mapRect(noClipMapRect).size());
                mapRect.setSize(revertScaleTransform.mapRect(mapRect).size());
            }
        } else if (layer->mapFrom) {
            // This layer's size is strict mode, needs follow the map source's DPR.
            layer->dpr = layer->mapFrom->devicePixelRatio();
        }

        // clip to WOutputViewport
        mapRect = mapRect & QRectF(QPointF(0, 0), outputViewport()->size());

        QSize pixelSize;
        const auto tmpSize = mapRect.size() * layer->dpr;

        if (layerFlags & WOutputLayer::DontClip) {
            pixelSize.rwidth() = qCeil(tmpSize.width());
            pixelSize.rheight() = qCeil(tmpSize.height());
        } else {
            // Limitation max buffer
            const auto maxSize = qMax(source->width(), source->height()) * layer->dpr;
            pixelSize.rwidth() = qCeil(qMin(tmpSize.width(), maxSize));
            pixelSize.rheight() = qCeil(qMin(tmpSize.height(), maxSize));
        }

        QMatrix4x4 renderMatrix = revertScaleTransform * viewportMatrix;
        if (isRef) {
            renderMatrix = layer->mapFromLayer->renderMatrix * renderMatrix;
        }

        // viewportMatrix is relative of the output buffer, but the layer
        // render buffer's pixelSize is not same as the output buffer, so
        // needs reset the x,y translate relative the render buffer of the layer.
        if (!renderMatrix.isIdentity()) {
            const auto tmp = renderMatrix.mapRect(QRectF(QPointF(0, 0), source->size()));
            renderMatrix(0, 3) -= tmp.x();
            renderMatrix(1, 3) -= tmp.y();
        }

        std::swap(mapRect, layer->mapRect);
        std::swap(noClipMapRect, layer->noClipMapRect);
        std::swap(pixelSize, layer->pixelSize);
        std::swap(renderMatrix, layer->renderMatrix);

        if (layer->pixelSize != pixelSize
            || layer->mapRect.size() != mapRect.size()
            || layer->renderMatrix != renderMatrix) {
            dirty = true;
        }
    }

    QRect mapToOutput((layer->mapRect.topLeft() * layer->dpr).toPoint(), layer->pixelSize);
    std::swap(mapToOutput, layer->mapToOutput);

    if (layer->mapToOutput != mapToOutput)
        dirty = true;

    return dirty;
}

wlr_buffer *OutputHelper::renderLayer(LayerData *layer, bool *dontEndRenderAndReturnNeedsEndRender)
{
    if (layer->mapRect.isEmpty()) {
        layer->clearCachedGeometry();
        return nullptr;
    }
    if (!layer->renderer)
        return nullptr;
    Q_ASSERT(!layer->pixelSize.isEmpty());

    layer->renderer->setSize(layer->pixelSize / layer->dpr);

    const bool alpha = !layer->layer->layer->flags().testFlag(WOutputLayer::NoAlpha);
    auto mode = layer->layer->layer->colorLoadPolicy();
    if (visualizeLayers()) {
        if (mode == WGlobal::ColorLoadPolicy::Clear) {
            qCWarning(lcWlRenderer) << "Layer" << layer->layer->layer
                                    << "requires Clear but visualizeLayers forces Preserve";
        }
        mode = WGlobal::ColorLoadPolicy::Preserve;
    }
    wlr_buffer *buffer = render(layer->renderer,
                                // TODO: Allows control format by WOutputLayer
                                alpha ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888,
                                WOutputBufferRenderer::DontConfigureSwapchain, mode);
    if (buffer) {
        if (dontEndRenderAndReturnNeedsEndRender) {
            *dontEndRenderAndReturnNeedsEndRender = true;
        } else {
            layer->renderer->endRender();
        }
    } else if (dontEndRenderAndReturnNeedsEndRender) {
        *dontEndRenderAndReturnNeedsEndRender = false;
    }

    return buffer;
}

struct Q_DECL_HIDDEN QScopedPointerWlArrayDeleter {
    static inline void cleanup(wl_array *pointer) {
        if (pointer)
            wl_array_release(pointer);
        delete pointer;
    }
};
typedef QScopedPointer<wl_array, QScopedPointerWlArrayDeleter> wl_array_pointer;

WOutputBufferRenderer *OutputHelper::afterRender(bool forceRender)
{
    if (m_highlight)
        m_highlight->sync();

    const bool vulkanRhi = renderWindow()->rhi()
        && renderWindow()->rhi()->backend() == QRhi::Vulkan;
    if (vulkanRhi)
        m_vulkanCursorLayerRendered = false;
    if (vulkanRhi && m_layers.size() == 1 && !retryingLayersInSoftware()
        && !outputViewport()->offscreen()) {
        LayerData *onlyLayer = m_layers.first();
        if ((onlyLayer->layer->layer->flags() & WOutputLayer::Cursor)
            && onlyLayer->layer->isEnabled() && onlyLayer->layer->needsComposite()
            && onlyLayer->renderer && onlyLayer->renderer->lastBuffer()
            && !onlyLayer->renderer->isDirty()
            && (!m_cursorRenderer || !m_cursorRenderer->isDirty())
            && tryFastVulkanHardwareCursor(onlyLayer)) {
            bool accepted = onlyLayer->layer->accept(outputViewport(), true);
            Q_ASSERT(accepted);
            cleanLayerCompositor();
            return bufferRenderer();
        }
    }

    if (m_layers.isEmpty()) {
        clearCursor();
        cleanLayerCompositor();
        return bufferRenderer();
    }

    // update layers
    wlr_output_layer_state_array layers;
    QList<LayerData*> needsCompositeLayers;
    layers.reserve(m_layers.size());
    needsCompositeLayers.reserve(m_layers.size());
    int firstCantRejectLayerIndex = m_layers.size();

    for (LayerData *i : std::as_const(m_layers)) {
        if (!i->layer->isEnabled())
            continue;

        // TODO: Should continue if the render format is changed
        if (!i->layer->needsComposite())
            continue;

        bool needsEndBuffer = false;
        auto buffer = renderLayer(i, &needsEndBuffer);
        if (!buffer)
            continue;

        layers.append({
            .layer = i->wlrLayer,
            .buffer = buffer,
            .src_box = {},
            .dst_box = {
                .x = i->mapToOutput.x(),
                .y = i->mapToOutput.y(),
                .width = i->mapToOutput.width(),
                .height = i->mapToOutput.height(),
            },
            .damage = &i->renderer->damageRing()->current,
            .accepted = false
        });

        if (needsEndBuffer) {
            // after get damage(&i->renderer->damageRing()->current)
            if (vulkanRhi
                && (i->layer->layer->flags() & WOutputLayer::Cursor)
                && (!i->renderer->lastFlushRegion().isEmpty()
                    || !i->renderer->lastRenderRegion().isEmpty())) {
                m_vulkanCursorLayerRendered = true;
            }
            i->renderer->endRender();
        }

        Q_ASSERT(!i->renderer->currentBuffer());
        needsCompositeLayers.append(i);

        if (firstCantRejectLayerIndex == m_layers.size() && !i->layer->tryReject())
            firstCantRejectLayerIndex = needsCompositeLayers.size() - 1;
    }

    if (layers.isEmpty()) {
        cleanLayerCompositor();
        cleanCursorRender();
        clearCursor();
        return bufferRenderer();
    }

    if (outputViewport()->offscreen()) {
        cleanLayerCompositor();
        return bufferRenderer();
    }

    static bool noHardwareLayers = qEnvironmentVariableIsSet("WAYLIB_NO_HARDWARE_LAYERS");
    wlr_drm_syncobj_timeline *probe = nullptr;
    quint64 point = 0;
    if (wlr_output_is_drm(output()) && !renderWindowD()->scanoutFenceDisabled)
        WRenderHelper::vulkanFrameFenceProbe(renderWindow()->rhi(), &probe, &point);
    const bool ok = !noHardwareLayers && !retryingLayersInSoftware()
        && WOutputHelper::testCommit(bufferRenderer()->currentBuffer(), layers, probe, point);
    // Capture reads the primary buffer. Non-cursor layers must be composited
    // into it; cursor planes stay for software_cursor_locks.
    const bool captureLocked = output() && output()->attach_render_locks > 0;
    int needsSoftwareCompositeBeginIndex = -1;
    int needsSoftwareCompositeEndIndex = -1;
    bool forceShadowRender = false;
    bool hasSoftwareCursor = false;

    {
        // Prefer the dedicated cursor plane over a generic overlay.
        auto topLayer = needsCompositeLayers.last();
        if (!retryingLayersInSoftware()
            && (topLayer->layer->layer->flags() & WOutputLayer::Cursor)) {
            if (tryToHardwareCursor(topLayer)) {
                Q_ASSERT(topLayer->renderer->lastBuffer() == layers.last().buffer);
                bool ok = topLayer->layer->accept(outputViewport(), true);
                Q_ASSERT(ok);
                needsCompositeLayers.removeLast();
                layers.removeLast();
            }
        } else {
            clearCursor();
        }
    }

    Q_ASSERT(needsCompositeLayers.size() == layers.size());
    for (int i = layers.length() - 1; i >= 0; --i) {
        const auto &state = layers.at(i);
        Q_ASSERT(state.buffer);
        OutputLayer *layer = needsCompositeLayers[i]->layer;

        const bool cursor = layer->layer->flags() & WOutputLayer::Cursor;
        // A software-cursor lock forbids the cursor plane (capture with
        // cursors and WLR_NO_HARDWARE_CURSORS both raise it), so the cursor
        // has to be composited instead of accepted as a layer.
        const bool isSoftwareCursor = cursor && (output()->software_cursor_locks > 0
            || needsCompositeLayers[i] == m_cursorLayer || m_cursorCommitFailed);
        hasSoftwareCursor |= isSoftwareCursor;
        // A capture reads only the primary buffer, so regular non-cursor
        // layers have to be composited into it while the output is locked.
        // Forced layers are the damage-highlight debug overlay and stay on
        // their own plane independently of capture.
        const bool pinToPrimary = isSoftwareCursor
            || (captureLocked && !cursor && !layer->forceLayer())
            || retryingLayersInSoftware();
        // If hardware layers is disabled on this output viewport
        // and this layer doesn't want force layer, should fallback
        // to software composite.
        if (needsSoftwareCompositeEndIndex == -1
            && (pinToPrimary
                || (outputViewport()->disableHardwareLayers() && !layer->forceLayer()))) {
            needsSoftwareCompositeEndIndex = i;
        }

        if (needsSoftwareCompositeEndIndex == -1) {
            if (ok && state.accepted) {
                bool ok = layer->accept(outputViewport(), true);
                Q_ASSERT(ok);
                continue;
            } else {
                needsSoftwareCompositeEndIndex = i;
            }
        }

        if (pinToPrimary || layer->forceLayer() || layer->keepLayer()
            // current layer can't reject, because the layes behind current layer
            // requset force composite.
            || i >= firstCantRejectLayerIndex) {
            Q_ASSERT(layer->needsComposite() || pinToPrimary);
            bool ok = layer->accept(outputViewport(), false);
            Q_ASSERT(ok);
            if (layer->forceLayer())
                forceShadowRender = true;
            needsSoftwareCompositeBeginIndex = i;
        } else if (!outputViewport()->ignoreSoftwareLayers()) {
            bool ok = layer->reject(outputViewport());
            Q_ASSERT(ok);
        }
    }

    if (needsSoftwareCompositeEndIndex == -1) // All layers need software composite
        needsSoftwareCompositeEndIndex = needsCompositeLayers.size() - 1;
    const int needsCompositeCount = needsSoftwareCompositeBeginIndex >= 0
                                        ? needsSoftwareCompositeEndIndex - needsSoftwareCompositeBeginIndex + 1
                                        : 0;
    if (needsCompositeCount > 0) {
        Q_ASSERT(layers.size() == needsCompositeLayers.size());
        // Don't use needsCompositeCount, rejected layers also should remove
        layers.remove(0, needsSoftwareCompositeEndIndex + 1);

        needsCompositeLayers = needsCompositeLayers.mid(needsSoftwareCompositeBeginIndex,
                                                        needsCompositeCount);
    } else {
        needsCompositeLayers.clear();
    }

    setLayers(layers);

    if (needsCompositeLayers.isEmpty()
        // Don't do anyting if this output viewport wants ignore software layers
        || (outputViewport()->ignoreSoftwareLayers() && !captureLocked && !hasSoftwareCursor)) {
        Q_ASSERT(!forceShadowRender);
        cleanLayerCompositor();
        return bufferRenderer();
    }

    return compositeLayers(needsCompositeLayers, forceRender);
}

WOutputBufferRenderer *OutputHelper::compositeLayers(const QList<LayerData*> layers,
                                                     bool forceRender)
{
    Q_ASSERT(!layers.isEmpty());

    if (!m_layerPorxyContainer) {
        m_layerPorxyContainer = new QQuickItem(renderWindow()->contentItem());
    }

    if (!m_layerCompositor) {
        m_layerCompositor = new WOutputBufferRenderer(renderWindow()->contentItem());
        m_layerCompositor->attachViewport(m_layerCompositorViewport,
                                          m_layerPorxyContainer.get(), true);
        m_layerCompositor->setOutput(m_output->output());
        m_layerCompositor->setVisible(false);
    }

    const QSizeF outputSize = m_output->size();
    if (m_layerProxys.size() <= layers.size())
        m_layerProxys.reserve(layers.size() + 1);

    if (m_layerProxys.isEmpty())
        m_layerProxys.append(new BufferRendererProxy(m_layerPorxyContainer));

    auto outputProxy = m_layerProxys.first();
    outputProxy->setRenderer(bufferRenderer());
    outputProxy->setSize(outputSize);
    outputProxy->setPosition({0, 0});
    outputProxy->setZ(0);

    m_layerPorxyContainer->setSize(outputSize);

    for (int i = 0; i < layers.count(); ++i) {
        const int j = i + 1;
        BufferRendererProxy *proxy = nullptr;
        if (j < m_layerProxys.size()) {
            proxy = m_layerProxys.at(j);
        } else {
            proxy = new BufferRendererProxy(m_layerPorxyContainer);
            if (visualizeLayers())
                createVisualRectangle(proxy, Qt::red);
            m_layerProxys.append(proxy);
        }

        LayerData *layer = layers.at(i);
        proxy->setRenderer(layer->renderer);
        proxy->setPosition(layer->mapRect.topLeft());
        proxy->setSize(layer->mapRect.size());
        proxy->setZ(layer->layer->layer->z());
    }

    // Clean
    const int usedProxyCount = layers.count() + 1;
    while (m_layerProxys.count() > usedProxyCount) {
        auto proxy = m_layerProxys.takeLast();
        proxy->setVisible(false);
        proxy->deleteLater();
    }

    // for the new QQuickItem
    renderWindowD()->updateDirtyNodes();

    const QSize bufferSize = pendingSize();
    const qreal dpr = devicePixelRatio();
    m_layerCompositor->setPixelSize(bufferSize);
    m_layerCompositor->setDevicePixelRatio(dpr);
    m_layerCompositorViewport->setRenderParameters({}, m_output->effectiveSourceRect(),
                                                   m_output->targetRect());

    const bool ok = render(m_layerCompositor,
                           this->output()->render_format,
                           forceRender ? WOutputBufferRenderer::RenderFlags(
                                             WOutputBufferRenderer::ForceRender)
                                       : WOutputBufferRenderer::RenderFlags(),
                           WGlobal::ColorLoadPolicy::Preserve);

    if (ok) {
        // stop primary render
        if (bufferRenderer()->currentBuffer())
            bufferRenderer()->endRender();
        return m_layerCompositor;
    }

    return bufferRenderer();
}

bool OutputHelper::commit(WOutputBufferRenderer *renderer)
{
    m_lastAcceptedSequence = 0;
    if (outputViewport()->offscreen()) {
        // Nothing is submitted to the output; like an uncommitted render,
        // the next real commit must present a full buffer.
        layerStateDirty = false;
        return true;
    }

    wlr_buffer *buffer = renderer ? renderer->currentBuffer() : nullptr;
    if (buffer) {
        setBuffer(buffer);

        const WDamageRegion &damageRegion = renderer->lastFlushRegion();
        // Re-committing a buffer from an earlier frame has no damage for this
        // commit; leave the damage state unset so the backend treats it as a
        // full commit instead of replaying that frame's partial damage hint.
        if (!needsFullCommit && !damageRegion.isEmpty() && !damageRegion.isFull) {
            WPixmanRegion bufferDamage =
                damageRegion.region.mappedOuter(renderer->sceneToBufferTransform());
            bufferDamage &= QRect(QPoint(), renderer->pixelSize());
            setDamage(bufferDamage);
        }
    }

    if (!prepareCommit() || !m_output)
        return false;

    // Bind feedback to this image/sequence; a failed commit must not mark
    // feedback for an unrelated buffer that happens to commit afterwards.
    const quint32 sequence = output()->commit_seq + 1;
    if (buffer && renderWindowD()->presentation) {
        auto &feedback = m_feedback[sequence];
        for (const auto &surface : std::as_const(renderWindowD()->paintedSurfaces)) {
            if (surface && surface->handle() && surface->framePacingOutput() == m_output->output()) {
                if (auto *item = wlr_presentation_surface_sampled(surface->handle()))
                    feedback.emplaceBack(item, wlr_presentation_feedback_destroy);
            }
        }
        if (feedback.isEmpty())
            m_feedback.remove(sequence);
    }

    bool accepted = false;
    const bool ok = commitPrepared(buffer, &accepted);
    if (!accepted)
        m_feedback.remove(sequence);
    if (ok && m_output) {
        layerStateDirty = false;
        m_cursorCommitPending = false;
        if (accepted) {
            needsFullCommit = false;
            m_lastAcceptedSequence = sequence;
        }
    }
    return ok;
}

void OutputHelper::setCursorFrontBuffer(wlr_buffer *buffer)
{
    auto *out = m_cursorOutput.get();
    if (out->cursor_front_buffer == buffer)
        return;
    auto *previous = out->cursor_front_buffer;
    out->cursor_front_buffer = buffer ? wlr_buffer_lock(buffer) : nullptr;
    wlr_buffer_unlock(previous);
}

void OutputHelper::clearCursor()
{
    if (m_cursorOutput) {
        if (m_planeCursor)
            wlr_output_cursor_destroy(m_planeCursor);
        if (!m_cursorOutput->hardware_cursor)
            setCursorFrontBuffer(nullptr);
    }
    m_planeCursor = nullptr;
    m_cursorOutput = nullptr;
    m_cursorLayer = nullptr;
    m_pendingCursor.reset();
    m_cursorCommitPending = false;
    // A detached cursor may use the hardware plane again on next attach.
    m_cursorCommitFailed = false;
    m_hardwareCursorSource = nullptr;
    m_vulkanCursorLayerRendered = false;
    invalidateVulkanCursorCache();
}

wlr_buffer *OutputHelper::renderCursorBuffer(const LayerData *layer, const QSize &pixelSize)
{
    auto *buffer = layer->renderer->lastBuffer();
    if (!m_cursorRenderer) {
        m_cursorRenderer = new WCursorBufferRenderer(renderWindow()->contentItem());
        if (visualizeLayers())
            m_cursorRenderer->setClearColor(Qt::cyan);
        m_cursorLayerProxy = new BufferRendererProxy(m_cursorRenderer);
        m_cursorRenderer->attachViewport(m_cursorViewport, m_cursorLayerProxy, false);
        m_cursorRenderer->setOutput(m_output->output());
        m_cursorRenderer->setVisible(false);
    }
    m_cursorLayerProxy->setRenderer(layer->renderer);
    m_cursorLayerProxy->setWidth(buffer->width);
    m_cursorLayerProxy->setHeight(buffer->height);

    m_cursorRenderer->setPixelSize(pixelSize);
    m_cursorRenderer->setDevicePixelRatio(1.0);
    m_cursorViewport->setRenderParameters({});
    renderWindowD()->updateDirtyNodes();

    if (!m_cursorRenderer->settleDamage())
        return m_cursorRenderer->lastBuffer();

    auto *result = render(m_cursorRenderer, DRM_FORMAT_ARGB8888, {},
                          WGlobal::ColorLoadPolicy::Clear);
    if (result)
        m_cursorRenderer->endRender();
    return result;
}

void OutputHelper::present(wlr_output_event_present *event)
{
    if (event->presented) {
        m_lastPresentSequence = event->commit_seq;
        m_lastPresentWhen = event->when;
        m_lastPresentValid = true;
    }
    const auto feedback = m_feedback.take(event->commit_seq);
    if (feedback.isEmpty() || !event->presented)
        return;
    auto basePresented = wlr_presentation_event{};
    wlr_presentation_event_from_output(&basePresented, event);
    const bool adaptiveSync = event->output
        && event->output->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    for (const auto &item : feedback) {
        if (!item)
            continue;
        auto presented = basePresented;
        // Match wlroots' presentation feedback semantics: v1 clients expect
        // refresh=0 while adaptive sync is active, and feedback obtained from
        // wlr_presentation_surface_sampled() is composited rather than scanned
        // out zero-copy.
        if (!wl_list_empty(&item->resources)) {
            auto *resource = wl_resource_from_link(item->resources.next);
            if (wl_resource_get_version(resource) == 1 && adaptiveSync)
                presented.refresh = 0;
        }
        if (!item->zero_copy)
            presented.flags &= ~WP_PRESENTATION_FEEDBACK_KIND_ZERO_COPY;
        wlr_presentation_feedback_send_presented(item.get(), &presented);
    }
}

bool OutputHelper::deferFrameDone(WSurface *surface)
{
    if (!surface || !output() || m_lastAcceptedSequence == 0
        || m_lastAcceptedSequence != output()->commit_seq) {
        return false;
    }
    auto &surfaces = m_pendingFrameDone[m_lastAcceptedSequence];
    if (!surfaces.contains(QPointer<WSurface>(surface)))
        surfaces.append(surface);
    return true;
}

void OutputHelper::frame()
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const bool hasPresent = m_lastPresentValid;
    const quint32 presentSequence = m_lastPresentSequence;
    const struct timespec presentWhen = m_lastPresentWhen;
    m_lastPresentValid = false;

    const auto pending = m_pendingFrameDone;
    m_pendingFrameDone.clear();
    for (auto it = pending.cbegin(); it != pending.cend(); ++it) {
        const bool usePresent = hasPresent && presentSequence == it.key()
            && (presentWhen.tv_sec != 0 || presentWhen.tv_nsec != 0);
        const struct timespec &when = usePresent ? presentWhen : now;
        for (const auto &surface : it.value()) {
            if (surface && surface->handle())
                surface->notifyFrameDone(when);
        }
    }
}

void OutputHelper::flushPendingFrameDone()
{
    if (m_pendingFrameDone.isEmpty())
        return;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const auto pending = m_pendingFrameDone;
    m_pendingFrameDone.clear();
    for (auto it = pending.cbegin(); it != pending.cend(); ++it) {
        for (const auto &surface : it.value()) {
            if (surface && surface->handle())
                surface->notifyFrameDone(now);
        }
    }
    m_lastPresentValid = false;
}

bool OutputHelper::tryFastVulkanHardwareCursor(const LayerData *layer)
{
    if (!renderWindow()->rhi()
        || renderWindow()->rhi()->backend() != QRhi::Vulkan) {
        return false;
    }
    if (!layer || !layer->renderer || !m_vulkanCursorPlaneValid)
        return false;

    auto *out = output();
    auto *sourceBuffer = layer->renderer->lastBuffer();
    if (!out || !out->enabled || !sourceBuffer || !m_planeCursor
        || out->hardware_cursor != m_planeCursor
        || !m_planeCursor->enabled || !m_planeCursor->visible
        || m_cursorOutput != out || m_cursorLayer != layer
        || m_cursorCommitFailed || m_vulkanCursorLayerRendered
        || !out->impl->set_cursor || !out->impl->move_cursor
        || out->software_cursor_locks > 0 || softwareCursorLocked
        || (outputViewport()->disableHardwareLayers() && !layer->layer->forceLayer())) {
        return false;
    }

    if (sourceBuffer != m_vulkanCursorSourceBuffer
        || m_vulkanCursorSourceRenderer != layer->renderer
        || out->cursor_front_buffer != m_vulkanCursorAppliedBuffer
        || out->transform != m_vulkanCursorTransform
        || outputViewport()->output()->size() != m_vulkanCursorOutputSize
        || !qFuzzyCompare(devicePixelRatio(), m_vulkanCursorDpr)) {
        return false;
    }

    const QSize imageSize(sourceBuffer->width, sourceBuffer->height);
    QSize pixelSize = imageSize;
    if (out->impl->get_cursor_sizes) {
        size_t count = 0;
        const auto *sizes = out->impl->get_cursor_sizes(out, &count);
        size_t i = 0;
        for (; i < count; ++i) {
            if (sizes[i].width >= sourceBuffer->width
                && sizes[i].height >= sourceBuffer->height) {
                pixelSize = QSize(sizes[i].width, sizes[i].height);
                break;
            }
        }
        if (i == count)
            return false;
    }
    if (pixelSize != m_vulkanCursorPixelSize)
        return false;

    const auto hotSpot = layer->renderMatrix.map(layer->layer->layer->cursorHotSpot()
                                                 * devicePixelRatio()).toPoint();
    if (hotSpot != m_cursorHotSpot)
        return false;
    if (m_planeCursor->width != uint32_t(pixelSize.width())
        || m_planeCursor->height != uint32_t(pixelSize.height())
        || m_planeCursor->hotspot_x != hotSpot.x()
        || m_planeCursor->hotspot_y != hotSpot.y()) {
        return false;
    }
    const QRect bufferRect(0, 0, pixelSize.width(), pixelSize.height());
    if (!bufferRect.contains(hotSpot))
        return false;

    const QPoint pos = layer->mapToOutput.topLeft() + hotSpot;
    wlr_box point { .x = pos.x(), .y = pos.y(), .width = 0, .height = 0 };
    const QSize outputSize = outputViewport()->output()->size();
    wlr_box_transform(&point, &point, out->transform, outputSize.width(), outputSize.height());
    const QPoint targetPoint(point.x, point.y);
    if (targetPoint != m_cursorPoint
        || m_planeCursor->x != targetPoint.x()
        || m_planeCursor->y != targetPoint.y()) {
        if (!out->impl->move_cursor(out, targetPoint.x(), targetPoint.y()))
            return false;
        m_planeCursor->x = targetPoint.x();
        m_planeCursor->y = targetPoint.y();
        m_cursorPoint = targetPoint;
        m_cursorCommitPending = true;
        scheduleFrame();
    }
    return true;
}

bool OutputHelper::tryToHardwareCursor(const LayerData *layer)
{
    const bool vulkanRhi = renderWindow()->rhi()
        && renderWindow()->rhi()->backend() == QRhi::Vulkan;
    if (vulkanRhi) {
        if (tryFastVulkanHardwareCursor(layer))
            return true;
        invalidateVulkanCursorCache();
    }

    auto *out = output();
    auto *buffer = layer->renderer->lastBuffer();
    if (!buffer || (out->hardware_cursor && out->hardware_cursor != m_planeCursor)) {
        clearCursor();
        return false;
    }

    m_cursorOutput = out;
    m_cursorLayer = layer;
    m_hardwareCursorSource = qobject_cast<WQuickCursor *>(layer->layer->layer->parent());
    softwareCursorLocked = out->software_cursor_locks > 0;
    const QSize imageSize(buffer->width, buffer->height);
    QSize pixelSize = imageSize;
    bool usePlane = out->impl->set_cursor && out->impl->move_cursor
        && !softwareCursorLocked
        && !m_cursorCommitFailed
        && (!outputViewport()->disableHardwareLayers() || layer->layer->forceLayer());

    if (out->impl->get_cursor_sizes) {
        size_t count = 0;
        const auto *sizes = out->impl->get_cursor_sizes(out, &count);
        size_t i = 0;
        for (; i < count; ++i) {
            if (sizes[i].width >= buffer->width && sizes[i].height >= buffer->height) {
                pixelSize = QSize(sizes[i].width, sizes[i].height);
                break;
            }
        }
        if (i == count)
            usePlane = false;
    }

    auto *woutput = outputViewport()->output();
    const bool configured = WCursorBufferRenderer::configureCursorSwapchain(
        woutput, pixelSize, DRM_FORMAT_ARGB8888, m_cursorRenderer.data());
    const bool needsRender = pixelSize != imageSize || out->impl->get_cursor_formats;
    auto *candidate = (configured && needsRender) ? renderCursorBuffer(layer, pixelSize) : buffer;
    if (!configured || !candidate) {
        usePlane = false;
        if (!WCursorBufferRenderer::prepareSoftwareCapture(woutput, imageSize,
                                                           m_cursorRenderer.data())) {
            clearCursor();
            return false;
        }
    } else {
        buffer = candidate;
    }

    const auto hotSpot = layer->renderMatrix.map(layer->layer->layer->cursorHotSpot()
                                                 * devicePixelRatio()).toPoint();
    if (usePlane) {
        const QRect bufferRect(0, 0, buffer->width, buffer->height);
        if (!bufferRect.contains(hotSpot)) {
            qCDebug(lcWlRenderer) << "Using software cursor on" << out->name
                                  << "for hotspot" << hotSpot << "outside" << bufferRect;
            usePlane = false;
        }
    }
    const auto pos = layer->mapToOutput.topLeft() + hotSpot;
    wlr_box point { .x = pos.x(), .y = pos.y(), .width = 0, .height = 0 };
    const auto size = outputViewport()->output()->size();
    wlr_box_transform(&point, &point, out->transform, size.width(), size.height());

    if (usePlane && renderWindow()->rhi()
        && renderWindow()->rhi()->backend() == QRhi::Vulkan) {
        m_cursorHotSpot = hotSpot;
        m_cursorPoint = QPoint(point.x, point.y);
        m_vulkanPendingSourceBuffer = layer->renderer->lastBuffer();
        m_vulkanPendingSourceRenderer = layer->renderer;
        m_vulkanPendingPixelSize = pixelSize;
        m_vulkanPendingTransform = out->transform;
        m_vulkanPendingOutputSize = outputViewport()->output()->size();
        m_vulkanPendingDpr = devicePixelRatio();
        m_pendingCursor.reset(wlr_buffer_lock(buffer));
        return true;
    }

    if (usePlane && !m_planeCursor)
        m_planeCursor = wlr_output_cursor_create(out);
    if (usePlane && m_planeCursor && out->impl->move_cursor(out, point.x, point.y)
        && out->impl->set_cursor(out, buffer, hotSpot.x(), hotSpot.y())) {
        m_planeCursor->enabled = true;
        m_planeCursor->visible = true;
        m_planeCursor->width = buffer->width;
        m_planeCursor->height = buffer->height;
        m_planeCursor->x = point.x;
        m_planeCursor->y = point.y;
        m_planeCursor->hotspot_x = hotSpot.x();
        m_planeCursor->hotspot_y = hotSpot.y();
        out->hardware_cursor = m_planeCursor;
        setCursorFrontBuffer(buffer);
        wlr_output_update_needs_frame(out);
        resetGlState();
        return true;
    }

    if (m_planeCursor) {
        wlr_output_cursor_destroy(m_planeCursor);
        m_planeCursor = nullptr;
    }

    setCursorFrontBuffer(buffer);
    resetGlState();
    return false;
}

bool OutputHelper::moveHardwareCursor(WQuickCursor *cursor)
{
    if (!output() || !wlr_output_is_drm(output()) || output()->software_cursor_locks
        || !m_planeCursor || output()->hardware_cursor != m_planeCursor
        || m_cursorCommitFailed || cursor != m_hardwareCursorSource
        || m_pendingCursor || (isDirty() && !m_cursorCommitPending)) {
        return false;
    }
    for (auto *layer : std::as_const(m_layers)) {
        if (layer->mapFrom || layer->layer->layer->parent() != cursor)
            continue;
        const QRect previous = layer->mapToOutput;
        updateLayerGeometry(layer);
        // A change in clipping requires a freshly rendered cursor buffer.
        if (previous.size() != layer->mapToOutput.size() || layer->mapRect != layer->noClipMapRect)
            return false;
        const auto pos = layer->mapToOutput.topLeft() + m_cursorHotSpot;
        wlr_box point { .x = pos.x(), .y = pos.y(), .width = 0, .height = 0 };
        const auto size = outputViewport()->output()->size();
        wlr_box_transform(&point, &point, output()->transform, size.width(), size.height());
        if (!output()->impl->move_cursor
            || !output()->impl->move_cursor(output(), point.x, point.y)) {
            return false;
        }
        m_planeCursor->x = point.x;
        m_planeCursor->y = point.y;
        if (m_vulkanCursorPlaneValid)
            m_cursorPoint = QPoint(point.x, point.y);
        m_cursorCommitPending = true;
        scheduleFrame();
        return true;
    }
    return false;
}

bool OutputHelper::flushHardwareCursor()
{
    if (!m_pendingCursor)
        return true;
    auto buffer = std::move(m_pendingCursor);
    auto *out = output();
    if (out && out->impl->move_cursor && out->impl->set_cursor) {
        if (!m_planeCursor)
            m_planeCursor = wlr_output_cursor_create(out);
        if (m_planeCursor && out->impl->move_cursor(out, m_cursorPoint.x(), m_cursorPoint.y())
            && out->impl->set_cursor(out, buffer.get(), m_cursorHotSpot.x(), m_cursorHotSpot.y())) {
            m_planeCursor->enabled = true;
            m_planeCursor->visible = true;
            m_planeCursor->width = buffer->width;
            m_planeCursor->height = buffer->height;
            m_planeCursor->x = m_cursorPoint.x();
            m_planeCursor->y = m_cursorPoint.y();
            m_planeCursor->hotspot_x = m_cursorHotSpot.x();
            m_planeCursor->hotspot_y = m_cursorHotSpot.y();
            out->hardware_cursor = m_planeCursor;
            setCursorFrontBuffer(buffer.get());
            wlr_output_update_needs_frame(out);
            if (renderWindow()->rhi()
                && renderWindow()->rhi()->backend() == QRhi::Vulkan
                && m_cursorLayer && m_vulkanPendingSourceBuffer
                && m_vulkanPendingSourceRenderer) {
                m_vulkanCursorPlaneValid = true;
                m_vulkanCursorSourceBuffer = m_vulkanPendingSourceBuffer;
                m_vulkanCursorSourceRenderer = m_vulkanPendingSourceRenderer;
                m_vulkanCursorPixelSize = m_vulkanPendingPixelSize;
                m_vulkanCursorAppliedBuffer = buffer.get();
                m_vulkanCursorTransform = m_vulkanPendingTransform;
                m_vulkanCursorOutputSize = m_vulkanPendingOutputSize;
                m_vulkanCursorDpr = m_vulkanPendingDpr;
                m_vulkanPendingSourceBuffer = nullptr;
                m_vulkanPendingSourceRenderer = nullptr;
            } else {
                invalidateVulkanCursorCache();
            }
            return true;
        }
    }

    if (m_planeCursor) {
        wlr_output_cursor_destroy(m_planeCursor);
        m_planeCursor = nullptr;
    }
    m_cursorCommitFailed = true;
    m_hardwareCursorSource = nullptr;
    invalidateVulkanCursorCache();
    if (m_cursorOutput)
        setCursorFrontBuffer(buffer.get());
    return false;
}

int WOutputRenderWindowPrivate::indexOfOutputHelper(const WOutputViewport *output) const
{
    for (int i = 0; i < outputs.size(); ++i) {
        if (outputs.at(i)->outputViewport() == output) {
            return i;
        }
    }

    return -1;
}

int WOutputRenderWindowPrivate::indexOfOutputLayer(const WOutputLayer *layer) const
{
    for (int i = 0; i < layers.size(); ++i) {
        if (layers.at(i)->layer == layer) {
            return i;
        }
    }

    return -1;
}

QSGRendererInterface::GraphicsApi WOutputRenderWindowPrivate::graphicsApi() const
{
    auto api = WRenderHelper::getGraphicsApi(rc());
    Q_ASSERT(api == WRenderHelper::getGraphicsApi());
    return api;
}

void WOutputRenderWindowPrivate::init()
{
    Q_ASSERT(m_renderer);
    Q_Q(WOutputRenderWindow);

    {
        // QML animations are otherwise advanced by Qt's fixed-interval
        // QUnifiedTimer, which is decoupled from output frames. Advancing them
        // from doRender() ties every animation to the rendered frame instead.
        animationDriver.reset(new QAnimationDriver());
        // The driver replaces Qt's fixed-interval timer, so the frame it is
        // advanced on has to be requested here as well: an animation that
        // starts while nothing repaints the scene (e.g. started by a timer or
        // by a state change that has not changed any visible property yet)
        // would otherwise never get a frame and stay frozen forever.
        bool ok = QObject::connect(animationDriver.data(), SIGNAL(started()),
                                   q, SLOT(requestInspectScene()));
        Q_ASSERT(ok);
        animationDriver->install();
    }

    if (QSGRendererInterface::isApiRhiBased(graphicsApi()) && !initRCWithRhi()) {
        Q_EMIT q->sceneGraphError(QQuickWindow::ContextNotAvailable,
                                  QStringLiteral("Cannot initialize the compositor QRhi"));
        return;
    }
    Q_ASSERT(context);
    q->create();
    rc()->m_renderWindow = q;

    for (auto output : std::as_const(outputs))
        init(output);
    updateSceneDPR();

    /* Ensure call the "requestRender" on later via Qt::QueuedConnection, if not will crash
    at "Q_ASSERT(prevDirtyItem)" in the QQuickItem, because the QQuickRenderControl::render
    will trigger the QQuickWindow::sceneChanged signal that trigger the
    QQuickRenderControl::sceneChanged, this is a endless loop calls.

    Functions call list:
    0. WOutput::requestRender
    1. QQuickRenderControl::render
    2. QQuickWindowPrivate::renderSceneGraph
    3. QQuickItemPrivate::addToDirtyList
    4. QQuickWindowPrivate::dirtyItem
    5. QQuickWindow::maybeUpdate
    6. QQuickRenderControlPrivate::maybeUpdate
    7. QQuickRenderControl::sceneChanged
    */
    // TODO: Get damage regions from the Qt, and use WOutputDamage::add instead of WOutput::update.
    // sceneChanged: polish+sync then inspect which outputs need a frame.
    // renderRequested: SG already in sync, only redraw/present (Qt: no sync()).
    bool ok = QObject::connect(rc(), SIGNAL(renderRequested()), q, SLOT(requestRenderJobs()));
    Q_ASSERT(ok);
    QObject::connect(rc(), &QQuickRenderControl::sceneChanged,
                     q, [this] {
        sceneGraphNeedsSync = true;
        requestInspectScene();
    });

    // for WSeat::filterUnacceptedEvent
    auto eventJunkman = new WEventJunkman(contentItem);
    QQuickItemPrivate::get(eventJunkman)->anchors()->setFill(contentItem);
    eventJunkman->setZ(std::numeric_limits<qreal>::lowest());

    Q_EMIT q->initialized();
}

void WOutputRenderWindowPrivate::init(OutputHelper *helper)
{
    QMetaObject::invokeMethod(helper, &WOutputHelper::scheduleFrame, Qt::QueuedConnection);
    helper->init();
    QObject::connect(helper->outputViewport(), &WOutputViewport::dependsChanged, helper, [this, helper] {
        sortOutputs();
        updateSceneDPR();
        helper->markFullDamage();
        helper->update();
    });

    for (auto layer : std::as_const(layers)) {
        if (layer->outputs().contains(helper->outputViewport())) {
            helper->attachLayer(layer);
        }
    }
}

bool WOutputRenderWindowPrivate::initRCWithRhi()
{
    W_Q(WOutputRenderWindow);

    QQuickRenderControlPrivate *rcd = QQuickRenderControlPrivate::get(rc());
    QSGRhiSupport *rhiSupport = QSGRhiSupport::instance();

#ifdef ENABLE_VULKAN_RENDER
    if (rhiSupport->rhiBackend() == QRhi::Vulkan) {
        if (!WRenderHelper::isVulkanRenderer(m_renderer))
            return false;
        vkInstance.reset(new QVulkanInstance());

        auto phdev = wlr_vk_renderer_get_physical_device(m_renderer);
        auto dev = wlr_vk_renderer_get_device(m_renderer);
        auto queue_family = wlr_vk_renderer_get_queue_family(m_renderer);

        auto instance = wlr_vk_renderer_get_instance(m_renderer);
        vkInstance->setVkInstance(instance);
        vkInstance->setApiVersion({1, 1, 0});
        // Report the exact instance extensions enabled by dde-wlroots. QVulkanInstance
        // adoption does not filter or query them, so hardcoding a list could
        // advertise extensions the instance does not actually have (or hide
        // VK_EXT_debug_utils / portability extensions that QRhi inspects).
        size_t extensionCount = 0;
        const char *const *enabledExtensions =
            wlr_vk_renderer_get_instance_extensions(m_renderer, &extensionCount);
        QByteArrayList extensions;
        extensions.reserve(int(extensionCount));
        for (size_t i = 0; i < extensionCount; ++i) {
            if (enabledExtensions[i])
                extensions.append(QByteArray(enabledExtensions[i]));
        }
        vkInstance->setExtensions(extensions);
        if (!vkInstance->create())
            return false;
        q->setVulkanInstance(vkInstance.data());

        auto gd = QQuickGraphicsDevice::fromDeviceObjects(phdev, dev, queue_family);
        q->setGraphicsDevice(gd);
    } else
#endif
    if (rhiSupport->rhiBackend() == QRhi::OpenGLES2) {
        Q_ASSERT(wlr_renderer_is_gles2(m_renderer));
        auto egl = wlr_gles2_renderer_get_egl(m_renderer);
        auto display = wlr_egl_get_display(egl);
        auto context = wlr_egl_get_context(egl);

        this->glContext = new QW::OpenGLContext(display, context, rc());
        bool ok = this->glContext->create();
        if (!ok)
            return false;

        q->setGraphicsDevice(QQuickGraphicsDevice::fromOpenGLContext(this->glContext));
    } else {
        return false;
    }

    QOffscreenSurface *offscreenSurface = nullptr;
    if (rhiSupport->rhiBackend() == QRhi::OpenGLES2) {
        offscreenSurface = new QW::OffscreenSurface(nullptr, q);
        offscreenSurface->create();
    }

    QSGRhiSupport::RhiCreateResult result = rhiSupport->createRhi(q, offscreenSurface);
    if (!result.rhi) {
        qCWarning(lcWlRenderer, "WOutput::initRhi: Failed to initialize QRhi");
        return false;
    }

    rcd->rhi = result.rhi;
    // Ensure the QQuickRenderControl don't reinit the RHI
    rcd->ownRhi = true;
    if (!rc()->initialize())
        return false;
    rcd->ownRhi = result.own;
    Q_ASSERT(rcd->rhi == result.rhi);
    Q_ASSERT(!swapchain);

    if (rhiSupport->rhiBackend() == QRhi::Vulkan) {
        WRenderHelper::addVulkanTeardownSweep(rcd->rhi, rcd->rhi);
        WVulkanTrace::activate(true);
    }
    return true;
}

void WOutputRenderWindowPrivate::updateSceneDPR()
{
    W_Q(WOutputRenderWindow);
    if (outputs.isEmpty()
        // Maybe the platform window is destroyed
        || !platformWindow) {
        return;
    }

    qreal maxDPR = 1.0;
    for (auto o : std::as_const(outputs)) {
        // A mirror samples its producer's texture at its own panel DPR.
        // It must not rescale the desktop or the X11 coordinate space.
        const auto *viewport = o->outputViewport();
        const auto *output = viewport->output();
        if (output && (output->isEnabled() || output->layout()) && viewport->depends().isEmpty())
            maxDPR = qMax(maxDPR, qreal(output->scale()));
    }
    if (qFuzzyCompare(maxDPR, platformWindow->devicePixelRatio()))
        return;

    setSceneDevicePixelRatio(maxDPR);
    Q_EMIT q->effectiveDevicePixelRatioChanged(maxDPR);
    // The change can arrive inside commit(), before resetState() clears
    // the dirty bit. Refresh shared glyph/texture resources on the next sync.
    for (auto *helper : std::as_const(outputs)) {
        if (helper->willBeEnabled())
            QMetaObject::invokeMethod(helper, [helper] {
                if (helper->output()) {
                    helper->markFullDamage();
                    helper->update();
                }
            }, Qt::QueuedConnection);
    }
}

void WOutputRenderWindowPrivate::sortOutputs()
{
    std::stable_sort(outputs.begin(), outputs.end(),
                     [] (const OutputHelper *o1, const OutputHelper *o2) {
        return o2->outputViewport()->depends().contains(o1->outputViewport());
    });
}

void WOutputRenderWindowPrivate::requestInspectScene()
{
    if (!isInitialized())
        return;

    if (!renderEnabled)
        return;

    if (inspectSceneStage != InspectSceneStage::EndInspect)
        return;

    if (inRendering) {
        pendingSceneInspectRequestAfterRender = true;
        return;
    }

    inspectSceneStage = InspectSceneStage::RequestPosted;
    QMetaObject::invokeMethod(q_func(), [this] {
            if (inspectSceneStage != InspectSceneStage::RequestPosted)
                return;
            inspectSceneAndScheduleFrames();
        }, Qt::QueuedConnection);
}

void WOutputRenderWindowPrivate::requestRenderJobs()
{
    // QQuickWindow::update() also drives grabs and render jobs. They need one
    // real begin/sync/render cycle even when the output has no scene damage.
    renderJobsRequested = true;
    requestInspectScene();
}

// ###: QQuickAnimatorController::advance symbol not export
static bool QQuickAnimatorController_advance(QQuickAnimatorController *ac)
{
    bool running = false;
    for (const QSharedPointer<QAbstractAnimationJob> &job : std::as_const(W_PRIVATE_MEMBER(*ac, QQuickAnimCtrl_m_animationRoots_tag{}))) {
        if (job->isRunning()) {
            running = true;
            break;
        }
    }

    for (QQuickAnimatorJob *job : std::as_const(W_PRIVATE_MEMBER(*ac, QQuickAnimCtrl_m_runningAnimators_tag{})))
        job->commit();

    return running;
}

void WOutputRenderWindowPrivate::inspectSceneAndScheduleFrames(OutputHelper *currentFrameOutput)
{
    if (!renderEnabled || outputs.isEmpty()) {
        if (inspectSceneStage == InspectSceneStage::RequestPosted)
            inspectSceneStage = InspectSceneStage::EndInspect;
        pendingSceneInspectRequestAfterRender = false;
        return;
    }

    Q_ASSERT(inspectSceneStage == InspectSceneStage::EndInspect
             || inspectSceneStage == InspectSceneStage::RequestPosted);
    Q_ASSERT(!inRendering);

    pendingSceneInspectRequestAfterRender = false;
    inspectSceneStage = InspectSceneStage::BeginInspect;

    W_Q(WOutputRenderWindow);
    for (OutputLayer *layer : std::as_const(layers))
        layer->beforeRender(q);

    // Drive plain QML animations from the frame itself, so their values for
    // this frame are taken before the scene is polished and synced. The
    // driver is thread-local, so rendering has to happen on the thread that
    // installed it.
    if (animationDriver->isRunning())
        animationDriver->advance(); // maybe make sceneGraphNeedsSync to true

    if (sceneGraphNeedsSync || renderJobsRequested) {
        inspectSceneStage = InspectSceneStage::BeforePolishItems;
        rc()->polishItems();
        inspectSceneStage = InspectSceneStage::AfterPolishItems;

        const bool vulkan = rhi && rhi->backend() == QRhi::Vulkan;
        const QScopedValueRollback activeWindow(s_vulkanRenderWindow, vulkan ? q : nullptr);
        if (rhi && !rc()->beginFrameChecked()) {
            inspectSceneStage = InspectSceneStage::EndInspect;
            if (rhi->isDeviceLost() || ++beginFailures >= 5) {
                renderEnabled = false;
                Q_EMIT q->sceneGraphError(QQuickWindow::ContextNotAvailable,
                                          QStringLiteral("Cannot begin Qt Quick scene synchronization"));
            } else {
                requestInspectScene();
            }
            return;
        }
        beginFailures = 0;

        inspectSceneStage = InspectSceneStage::BeforeSync;
        // Painting other viewports can consume Qt's coalesced notification.
        // Rearm it before syncing new scene changes.
        if (renderer)
            renderer->clearChangedFlag();
        rc()->sync();
        inspectSceneStage = InspectSceneStage::AfterSync;

        if (rhi && !rc()->endFrameChecked()) {
            inspectSceneStage = InspectSceneStage::EndInspect;
            renderEnabled = false;
            Q_EMIT q->sceneGraphError(QQuickWindow::ContextNotAvailable,
                                      QStringLiteral("Cannot submit Qt Quick scene synchronization"));
            return;
        }
        resetGlState();
        if (glContext)
            glContext->doneCurrent();

        sceneGraphNeedsSync = false;
    }

    // Commit animator values after sync, before damage settle, so updatePaintNode
    // cannot clobber them and settleDamage still sees the matrix change.
    // Inspect does not need this: beforeNodeSync already update()s while jobs run.
    animatorRunning = QQuickAnimatorController_advance(animationController.get());
    inspectSceneStage = InspectSceneStage::EndInspect;

    for (auto *helper : std::as_const(outputs)) {
        helper->inspectDirty();
        if (helper != currentFrameOutput && helper->isDirty())
            helper->scheduleFrame();
    }
    if (renderJobsRequested && !currentFrameOutput) {
        for (auto *helper : std::as_const(outputs)) {
            if (helper->output() && helper->willBeEnabled()) {
                wlr_output_update_needs_frame(helper->output());
                break;
            }
        }
    }
}

void WOutputRenderWindowPrivate::render(OutputHelper *helper, bool doCommit)
{
    if (!renderEnabled)
        return;

    do {
        // Never commit a buffer while a page flip is still pending: the DRM
        // backend tracks the pending state pointer and a second commit here
        // loses the flip completion, freezing the output.
        if (helper->framePending())
            break;

        auto *outputPrivate = WOutputViewportPrivate::get(helper->outputViewport());
        // Render if output will be enabled OR has extraState to commit
        // Note: Even when disabling, we need to render once to commit the disabled state
        // (extraState will contain the ENABLED=false change)
        const bool shouldRender = helper->willBeEnabled() || helper->extraState();
        if (Q_UNLIKELY(!outputPrivate->renderable()) || !shouldRender)
            break;

        // Consume a pending scene inspect before rendering. Some scene graph
        // resources are released by Qt in AfterRenderingStage jobs (for
        // example WSurfaceItemContent's texture provider). Without sync()
        // between two render() calls, the old QSG nodes remain in the graph
        // while their material still points at the released QSGTexture, and
        // the next render crashes in material comparison. Only consume
        // RequestPosted here; sceneChanged() emitted by sync() itself must
        // not retrigger inspection.
        if (inspectSceneStage == InspectSceneStage::RequestPosted)
            inspectSceneAndScheduleFrames(helper);
        if (!renderEnabled || !helper->output())
            break;

        if (helper->outputViewport()->devicePixelRatio() < helper->outputViewport()->output()->scale())
            helper->inspectDirty();

        const bool dirty = helper->isDirty();
        if (!helper->needsFrame() && !renderJobsRequested && Q_UNLIKELY(!dirty))
            break;

        doRender(helper, doCommit && (dirty || helper->needsFrame()));
    } while(false);

    if (pendingSceneInspectRequestAfterRender)
        requestInspectScene();

    if (animatorRunning || animationDriver->isRunning()) {
        // If the frame is idle, calle the schedule frame maybe dead loop
        if (helper->framePending())
            helper->update();
        else
            requestInspectScene();
    }
}

void WOutputRenderWindowPrivate::doRender(OutputHelper *helper, bool doCommit, bool forceRender)
{
    Q_ASSERT(helper);
    Q_ASSERT(rendererList.isEmpty());
    Q_ASSERT(!inRendering);
    Q_ASSERT(inspectSceneStage < InspectSceneStage::BeginInspect);

    inRendering = true;
    renderJobsRequested = false;
    [[maybe_unused]] auto cleanup = qScopeGuard([this] { inRendering = false; });

    W_Q(WOutputRenderWindow);
    const bool vulkan = rhi && rhi->backend() == QRhi::Vulkan;
    const bool useFence = vulkan && doCommit && wlr_output_is_drm(helper->output())
        && !scanoutFenceDisabled && !helper->extraState()
        && !helper->outputViewport()->offscreen()
        && WRenderHelper::ensureVulkanFrameFence(rhi, m_renderer);
    frameFailed = false;
    synchronizationFailed = false;
    captureNeedsCompletion = false;
    paintedSurfaces.clear();
    const QScopedValueRollback activeWindow(s_vulkanRenderWindow, vulkan ? q : nullptr);
    helper->snapshotFrameConfig(helper->outputViewport());

    if (rhi && !rc()->beginFrameChecked(useFence)) {
        frameFailed = true;
        helper->resetState();
        helper->markFullDamage();
        if (rhi->isDeviceLost() || ++beginFailures >= 5) {
            renderEnabled = false;
            helper->rejectPendingCommit();
            Q_EMIT q->sceneGraphError(QQuickWindow::ContextNotAvailable,
                                      QStringLiteral("Cannot begin the compositor frame"));
        } else {
            helper->update();
        }
        return;
    }
    beginFailures = 0;

    if (vulkan) {
        WVulkanTrace::beginFrame(q);
        WRenderHelper::resetVulkanFrameAliasLists(m_renderer);
        if (!stageBatchDisabled) {
            if (WRenderHelper::beginTextureSyncBatch(rc(), m_renderer, !stageQueueVerified)) {
                if (!stageQueueVerified)
                    WRenderHelper::setStageAsyncEnabled(m_renderer, true);
                stageQueueVerified = true;
            } else {
                stageBatchDisabled = true;
                WRenderHelper::setStageAsyncEnabled(m_renderer, false);
            }
        }
    }

    Q_EMIT q->beforeRendering();
    runAndClearJobs(&beforeRenderingJobs);

    QPointer<WOutputBufferRenderer> primaryRenderer, bufferRenderer;
    bool primaryChanged = false;
    if (helper->output() && helper->willBeEnabled() && !frameFailed) {
        presentationOutput = doCommit && !helper->outputViewport()->offscreen()
            ? helper->outputViewport()->output() : nullptr;
        collectClientSamples = vulkan;
        primaryRenderer = helper->bufferRenderer();
        const auto renderFlags = forceRender
            ? WOutputBufferRenderer::RenderFlags(WOutputBufferRenderer::ForceRender)
            : WOutputBufferRenderer::RenderFlags();
        const bool primaryReady = helper->render(primaryRenderer, helper->output()->render_format, renderFlags,
                                                  helper->outputViewport()->colorLoadPolicy()) != nullptr;
        if (primaryReady) {
            // Layer composition can end the primary render before commit.
            primaryChanged = primaryRenderer->currentBuffer()
                && !primaryRenderer->lastFlushRegion().isEmpty();
            // A reused buffer has empty flush/render regions; do not feed the
            // previous frame's damage to the highlight overlay a second time.
            if (primaryRenderer->currentBuffer()
                && (!primaryRenderer->lastFlushRegion().isEmpty()
                    || !primaryRenderer->lastRenderRegion().isEmpty())) {
                helper->addHighlightFrame(primaryRenderer);
            }
            bufferRenderer = helper->afterRender(forceRender);
        } else {
            frameFailed = true;
        }
        presentationOutput = nullptr;
        collectClientSamples = false;
        releaseClientSamples();
    }
    if (bufferRenderer && bufferRenderer->currentBuffer())
        WOutputViewportPrivate::get(helper->outputViewport())->setFrameRenderer(bufferRenderer);
    rendererList.clear();

    Q_EMIT q->afterRendering();
    runAndClearJobs(&afterRenderingJobs);

    if (vulkan) {
        q->finishTextureSampling(0);
        synchronizationFailed |= !WRenderHelper::flushTextureSyncBatch(m_renderer);
    }
    if (rhi) {
        // WBufferRenderer::render() only submits its commands. The buffers rendered
        // for this frame are about to be used by the backend and capture clients,
        // so wait for the GPU once here. It must be before endFrame(): outside of
        // a frame QRhi::finish() does nothing on OpenGL.
        if (rhi->backend() == QRhi::OpenGLES2)
            rhi->finish();
        synchronizationFailed |= !rc()->endFrameChecked(useFence);
    }

    bool asyncCommit = false;
    if (vulkan && !synchronizationFailed) {
        wlr_drm_syncobj_timeline *timeline = nullptr;
        quint64 point = 0;
        // Qt submits without waiting. CPU consumers, nested outputs and
        // cursor content updates on outputs without a cursor-plane fence
        // need completion before commit.
        const bool cursorNeedsSync = helper->m_pendingCursor
            && (!helper->output()
                || !wlr_output_is_drm(helper->output())
                || !wlr_output_cursor_in_fence_supported(helper->output()));
        asyncCommit = useFence && !frameFailed && !captureNeedsCompletion
            && bufferRenderer && bufferRenderer->currentBuffer() && helper->output()
            && !cursorNeedsSync && !helper->output()->attach_render_locks
            && WRenderHelper::lastVulkanFrameFence(rhi, &timeline, &point);
        if (asyncCommit)
            helper->setWaitTimeline(timeline, point);
        else
            synchronizationFailed |= rhi->finish() != QRhi::FrameOpSuccess;
        if (!frameFailed && !synchronizationFailed && doCommit)
            frameFailed = !helper->flushHardwareCursor();
    }
    frameFailed |= synchronizationFailed;
    helper->m_pendingCursor.reset();

    // prevent gles2-render exception in wlroots.
    // wlroots may have render operations after commit, so do
    // not move the location during the reset operation.
    // eg: screencopy ext-image-capture
    resetGlState();

    QList<QPointer<WOutput>> committedOutputs;

    const bool primaryNeedsPublish = helper->needsFullCommit || primaryChanged;
    bool didCommit = false;
    if (doCommit && !frameFailed && helper->output()) {
        didCommit = helper->commit(bufferRenderer);
        if (didCommit)
            committedOutputs.append(helper->outputViewport()->output());
        else if (asyncCommit) {
            scanoutFenceDisabled = true;
            WRenderHelper::disableVulkanFrameFence(rhi);
            if (rhi->finish() != QRhi::FrameOpSuccess)
                synchronizationFailed = true;
        }
    }

    if (didCommit && primaryNeedsPublish) {
        // A published source texture can dirty its proxies after the scene
        // inspection. Wake the mirrors even when the rest of QML is idle.
        for (auto *dependent : std::as_const(outputs)) {
            if (dependent == helper
                || !dependent->outputViewport()->depends().contains(helper->outputViewport()))
                continue;
            if (rhi) {
                requestInspectScene();
                break; // One inspection settles the damage for every viewport.
            }
            dependent->bufferRenderer()->markFullDamage();
            dependent->scheduleFrame();
        }
    }

    const bool rendered = bufferRenderer && bufferRenderer->currentBuffer();
    if (frameFailed && primaryRenderer && primaryRenderer->currentBuffer())
        primaryRenderer->discardRender();
    if (bufferRenderer && bufferRenderer != primaryRenderer && frameFailed)
        bufferRenderer->discardRender();
    if (bufferRenderer)
        bufferRenderer->endRender();
    else if (primaryRenderer && primaryRenderer->currentBuffer())
        primaryRenderer->endRender();

    // endRender() consumes the viewport damage. If the rendered buffer was
    // not committed, the next commit must present a buffer with full damage.
    if (rendered && !didCommit && helper->outputViewport() && !helper->outputViewport()->offscreen())
        helper->needsFullCommit = true;
    // The layer compositor is an internal pass that is not damage
    // tracked, so its lastFlushRegion() is always full: feeding it to
    // the highlight overlay painted the whole output solid and kept
    // doing so on every frame. The primary pass already carries the
    // scene damage that drives the layers, and is recorded above.
    helper->resetState();
    if (helper->output() && (frameFailed || (doCommit && !didCommit))) {
        if (synchronizationFailed) {
            helper->rejectPendingCommit();
        } else {
            helper->markFullDamage();
            // A synchronous retry adds another Wayland idle callback while
            // the idle queue is being drained. After a VT release this can
            // keep retrying without ever dispatching the seat's pause event.
            QTimer::singleShot(std::chrono::milliseconds(16), helper, &OutputHelper::update);
        }
    }
    if (vulkan)
        runAndClearJobs(&afterSwapJobs);

    resetGlState();

    // On Intel&Nvidia multi-GPU environment, wlroots using Intel card do render for all
    // outputs, and blit nvidia's output buffer in drm_connector_state_update_primary_fb,
    // the 'blit' behavior will make EGL context to Nvidia renderer. So must done current
    // OpenGL context here in order to ensure QtQuick always make EGL context to Intel
    // renderer before next frame.
    if (glContext)
        glContext->doneCurrent();

    inRendering = false;
    Q_EMIT q->renderEnd(committedOutputs);
    if (vulkan)
        WVulkanTrace::endFrame(q, committedOutputs.size());
    if (synchronizationFailed) {
        renderEnabled = false;
        Q_EMIT q->sceneGraphError(QQuickWindow::ContextNotAvailable,
                                  QStringLiteral("Cannot complete the compositor frame"));
    }
}

static QQuickRenderControl *createOutputRenderControl()
{
    WSGContext::ensureInstalled();
    return new RenderControl();
}

// TODO: Support QWindow::setCursor
WOutputRenderWindow::WOutputRenderWindow(QObject *parent)
    : QQuickWindow(*new WOutputRenderWindowPrivate(this), createOutputRenderControl())
{
    setObjectName(QW::RenderWindow::id());

    if (parent)
        QObject::setParent(parent);

    connect(contentItem(), &QQuickItem::widthChanged, this, &WOutputRenderWindow::widthChanged);
    connect(contentItem(), &QQuickItem::heightChanged, this, &WOutputRenderWindow::heightChanged);
    // renderwindow inherits qquickwindow, default no focusscope-isolation & no focus on contentItem(QQuickRootItem) when startup
    // setFocus(true) to deliver focus to children on startup,
    // set focusscope to persist & restore in-scope focusItem, even after other item takes away the focus
    // see [QQuickApplicationWindow](qt6/qtdeclarative/src/quicktemplates/qquickapplicationwindow.cpp)
    contentItem()->setFlag(QQuickItem::ItemIsFocusScope);
    contentItem()->setFocus(true);

    {
        const QByteArray raw = qgetenv("WAYLIB_DEBUG_DAMAGE").trimmed().toLower();
        DamageVisual visual = DamageVisual::Off;
        if (raw == "highlight" || raw == "1" || raw == "true" || raw == "on")
            visual = DamageVisual::Highlight;
        if (visual != DamageVisual::Off)
            qCInfo(lcWlRenderer) << "WAYLIB_DEBUG_DAMAGE=" << raw.constData();
        d_func()->damageVisual = visual;
    }

    qGuiApp->installEventFilter(this);
}

WOutputRenderWindow::~WOutputRenderWindow()
{
    Q_D(WOutputRenderWindow);
    // Drop frame/needs_frame listeners while outputs are still usable;
    // ~WListenerOwner teardowns cross-object groups automatically.
    d->listenerOwner.reset();

    qGuiApp->removeEventFilter(this);

    renderControl()->disconnect(this);
    auto *renderRhi = rhi();
    const bool vulkan = renderRhi && renderRhi->backend() == QRhi::Vulkan;
    if (vulkan) {
        renderRhi->finish();
        WRenderHelper::resetVulkanFrameFence(renderRhi);
    }
    renderControl()->invalidate();
    // Blit RHI managers are QObject children of this window and import the
    // RenderControl-owned GL context. Destroy them here, before
    // delete renderControl() frees that context. Otherwise QRhi::~QRhi()
    // makeCurrent() SIGSEGVs during QObject::deleteChildren().
    WRenderBufferNode::destroyWindowDataManagers(this);
    if (vulkan) {
        // Scene graph invalidation can queue more texture cleanup jobs.
        // Run them before destroying the QRhi their textures belong to.
        d->runAndClearJobs(&d->afterSwapJobs);
        WRenderHelper::finishVulkanRetirements(renderRhi);
    }
    delete renderControl();
    if (vulkan)
        WRenderHelper::flushDeferredVulkanCleanups();
}

void WOutputRenderWindow::setDamageTrackingEnabled(bool enabled)
{
    // Each renderer applies the mode in its next settle, so every output
    // picks it up on its next rendered frame. No frame is scheduled here.
    WSGBatchRenderer::Renderer::setDamageTrackingEnabled(enabled);
}

bool WOutputRenderWindow::damageTrackingEnabled()
{
    return WSGBatchRenderer::Renderer::damageTrackingEnabled();
}

QQuickRenderControl *WOutputRenderWindow::renderControl() const
{
    auto wd = QQuickWindowPrivate::get(this);
    return wd->renderControl;
}

void WOutputRenderWindow::attach(WOutputViewport *output)
{
    Q_D(WOutputRenderWindow);

    Q_ASSERT(output->output());
    const bool containsOutput = d->containsOutput(output->output());
    auto newOutput = new OutputHelper(output, this);
    d->outputs << newOutput;
    d->sortOutputs();

    if (d->m_renderer) {
        auto wlrOut = newOutput->output();
        if (wlrOut->renderer != d->m_renderer)
            wlr_output_init_render(wlrOut, d->m_allocator, d->m_renderer);
        Q_EMIT outputViewportInitialized(output);
    }

    if (!containsOutput) {
        auto *wlrOut = newOutput->output();
        auto *woutput = output->output();
        auto *owner = d->listenerOwner.get();
        // On hot-unplug WBackend deletes WOutput from the native destroy
        // callback; ~WOutput::teardown() drops this owner group before
        // wlr_output_finish asserts empty frame/needs_frame lists.
        // One frame listener per WOutput; an output can briefly have more
        // than one viewport helper during replacement, so render every
        // helper currently attached to this output.
        woutput->listeners(owner)->add(&wlrOut->events.frame, this, [d, wlrOut] {
            // The frame event reports the previous page flip completion. Drain
            // its Vulkan surface callbacks before rendering the next frame so
            // a commit made in this same callback cannot be mistaken for the
            // frame that just completed.
            for (auto *helper : std::as_const(d->outputs)) {
                if (helper->output() == wlrOut)
                    helper->frame();
            }
            for (auto *helper : std::as_const(d->outputs)) {
                if (helper->output() != wlrOut)
                    continue;
                // Maybe trigger by animator
                if (helper->sceneNeedsInspectWhenFrame) {
                    helper->sceneNeedsInspectWhenFrame = false;
                    d->inspectSceneAndScheduleFrames(helper);
                }

                d->render(helper, true);
            }
        });
        woutput->listeners(owner)->add(&wlrOut->events.needs_frame, woutput,
                                       &WOutput::scheduleFrame);
    }

    if (!d->isInitialized())
        return;

    d->updateSceneDPR();
    d->init(newOutput);
    newOutput->update();

    if (!newOutput->layers().isEmpty()) {
        if (auto od = WOutputViewportPrivate::get(output)) {
            od->notifyLayersChanged();
            od->notifyHardwareLayersChanged();
        }
    }
}

void WOutputRenderWindow::detach(WOutputViewport *output)
{
    Q_D(WOutputRenderWindow);

    int index = d->indexOfOutputHelper(output);
    Q_ASSERT(index >= 0);

    auto outputHelper = d->outputs.takeAt(index);
    const auto hasLayer = !outputHelper->layers().isEmpty();

    // During destruction, ~WOutputRenderWindow() already reset
    // listenerOwner — teardown() removed all listener groups from every
    // WOutput. Calling removeListeners here is redundant and triggers
    // "no listener group" warnings (or Q_ASSERT on null owner).
    if (!d->inDestructor) {
        if (auto *woutput = output->output()) {
            auto *owner = d->listenerOwner.get();
            woutput->listeners(owner)->disconnectFor(outputHelper);
            if (!d->containsOutput(woutput))
                woutput->removeListeners(owner);
        }
    }

    outputHelper->invalidate();
    outputHelper->deleteLater();

    if (d->inDestructor || !d->isInitialized())
        return;

    d->updateSceneDPR();

    if (hasLayer) {
        if (auto od = WOutputViewportPrivate::get(output)) {
            od->notifyLayersChanged();
            od->notifyHardwareLayersChanged();
        }
    }
}

void WOutputRenderWindow::attach(WOutputLayer *layer, WOutputViewport *output)
{
    Q_D(WOutputRenderWindow);

    auto wapper = d->ensureOutputLayer(layer);
    Q_ASSERT(!wapper->outputs().contains(output));
    wapper->outputs().append(output);

    auto outputHelper = d->getOutputHelper(output);
    if (outputHelper && outputHelper->attachLayer(wapper))
        outputHelper->update();

    connect(layer, &WOutputLayer::flagsChanged,
            outputHelper, &OutputHelper::update);
    connect(layer, &WOutputLayer::colorLoadPolicyChanged,
            outputHelper, &OutputHelper::update);
    connect(layer, &WOutputLayer::zChanged,
            outputHelper, &OutputHelper::update);

    if (auto od = WOutputViewportPrivate::get(output)) {
        od->notifyLayersChanged();
        od->notifyHardwareLayersChanged();
    }
}

void WOutputRenderWindow::attach(WOutputLayer *layer, WOutputViewport *output,
                                 WOutputViewport *mapFrom, QQuickItem *mapTo)
{
    Q_ASSERT(mapTo->window() == this);

    attach(layer, output);
    Q_D(WOutputRenderWindow);

    OutputLayer *wapper = d->getOutputLayer(layer);
    Q_ASSERT(wapper);

    OutputHelper *helper = d->getOutputHelper(output);
    Q_ASSERT(helper);

    auto layerData = helper->getLayer(wapper);
    Q_ASSERT(layerData);

    layerData->mapFrom = d->getOutputHelper(mapFrom);
    Q_ASSERT(layerData->mapFrom);
    layerData->mapFromLayer = layerData->mapFrom->getLayer(wapper);
    Q_ASSERT(layerData->mapFromLayer);
    layerData->mapTo = mapTo;
}

void WOutputRenderWindow::detach(WOutputLayer *layer, WOutputViewport *output)
{
    Q_D(WOutputRenderWindow);

    Q_ASSERT(d->indexOfOutputLayer(layer) >= 0);
    auto wapper = d->ensureOutputLayer(layer);
    Q_ASSERT(wapper->outputs().contains(output));
    wapper->outputs().removeOne(output);

    auto outputHelper = d->getOutputHelper(output);
    if (!outputHelper)
        return;

    bool ok = layer->disconnect(outputHelper);
    Q_ASSERT(ok);

    outputHelper->detachLayer(wapper);
    outputHelper->update();

    if (auto od = WOutputViewportPrivate::get(output)) {
        od->notifyLayersChanged();
        od->notifyHardwareLayersChanged();
    }
}

QList<WOutputLayer *> WOutputRenderWindow::layers(const WOutputViewport *output) const
{
    Q_D(const WOutputRenderWindow);

    QList<WOutputLayer*> list;

    int index = d->indexOfOutputHelper(output);
    Q_ASSERT(index >= 0);
    OutputHelper *helper = d->outputs.at(index);

    for (auto l : std::as_const(helper->layers()))
        list << l->layer->layer;

    return list;
}

QList<WOutputLayer *> WOutputRenderWindow::hardwareLayers(const WOutputViewport *output) const
{
    Q_D(const WOutputRenderWindow);

    QList<WOutputLayer*> list;

    int index = d->indexOfOutputHelper(output);
    Q_ASSERT(index >= 0);
    OutputHelper *helper = d->outputs.at(index);

    for (auto l : std::as_const(helper->layers()))
        if (l->layer->layer->inOutputsByHardware().contains(output))
            list << l->layer->layer;

    return list;
}

WOutputHelper *WOutputRenderWindow::getOutputHelper(WOutputViewport *output) const
{
    Q_D(const WOutputRenderWindow);
    return d->getOutputHelper(output);
}

namespace {
class BufferNodeDumpJob : public QRunnable
{
public:
    BufferNodeDumpJob(QQuickWindow *window, const QString &dir, QQuickItem *rootItem)
        : m_window(window)
        , m_dir(dir)
        , m_rootItem(rootItem)
    {
    }

    void run() override
    {
        if (m_window)
            WRenderBufferNode::dumpTextures(m_window, m_dir, m_rootItem);
    }

private:
    QPointer<QQuickWindow> m_window;
    QString m_dir;
    QQuickItem *m_rootItem = nullptr;
};
}

void WOutputRenderWindow::requestBufferNodeDump(const QString &dir, QQuickItem *rootItem)
{
    if (dir.isEmpty())
        return;
    // The dump reads dmabuf textures, which needs the renderer's context, so it
    // runs after a frame rather than on the caller's thread.
    scheduleRenderJob(new BufferNodeDumpJob(this, dir, rootItem),
                      QQuickWindow::AfterRenderingStage);

    W_D(WOutputRenderWindow);
    d->requestRenderJobs();
}

void WOutputRenderWindow::init(wlr_renderer *renderer, wlr_allocator *allocator)
{
    Q_D(WOutputRenderWindow);
    Q_ASSERT(!d->m_renderer);
    Q_ASSERT(!d->m_allocator);
    Q_ASSERT(renderer);
    Q_ASSERT(allocator);

    d->m_renderer = renderer;
    d->m_allocator = allocator;

    for (auto output : std::as_const(d->outputs)) {
        auto wlrOut = output->output();
        if (wlrOut->renderer != d->m_renderer)
            wlr_output_init_render(wlrOut, d->m_allocator, d->m_renderer);
        Q_EMIT outputViewportInitialized(output->outputViewport());
    }

    if (d->componentCompleted) {
        d->init();
    }
}

wlr_renderer *WOutputRenderWindow::renderer() const
{
    Q_D(const WOutputRenderWindow);
    return d->m_renderer;
}

wlr_allocator *WOutputRenderWindow::allocator() const
{
    Q_D(const WOutputRenderWindow);
    return d->m_allocator;
}

WBufferRenderer *WOutputRenderWindow::currentRenderer() const
{
    Q_D(const WOutputRenderWindow);
    return d->rendererList.isEmpty() ? nullptr : d->rendererList.top();
}

bool WOutputRenderWindow::inRendering() const
{
    Q_D(const WOutputRenderWindow);
    return d->inRendering;
}

bool WOutputRenderWindow::frameRenderingFailed() const
{
    Q_D(const WOutputRenderWindow);
    return d->frameFailed || d->synchronizationFailed;
}

void WOutputRenderWindow::requireCaptureCompletion()
{
    Q_D(WOutputRenderWindow);
    d->captureNeedsCompletion = true;
}

void WOutputRenderWindow::retrySurfaceImport(QQuickItem *item)
{
    Q_D(WOutputRenderWindow);
    if (d->inRendering)
        d->frameFailed = true;
    // Do not let sync consume the retry while traversing the dirty list.
    QMetaObject::invokeMethod(item, &QQuickItem::update, Qt::QueuedConnection);
}

void WOutputRenderWindow::setPresentation(WPresentation *presentation)
{
    Q_D(WOutputRenderWindow);
    d->presentation = presentation;
}

bool WOutputRenderWindow::needsSurfaceDrawCallback(WSurface *surface) const
{
    Q_D(const WOutputRenderWindow);
    return WVulkanTrace::enabled() || (d->presentation && d->presentation->hasFeedbackForSurface(surface));
}

void WOutputRenderWindow::notifySurfaceFrameDone(WSurface *surface)
{
    Q_D(WOutputRenderWindow);
    if (!surface)
        return;
    auto *pacingOutput = surface->framePacingOutput();
    const bool defer = d->rhi && d->rhi->backend() == QRhi::Vulkan
        && WRenderHelper::isVulkanRenderer(renderer()) && pacingOutput;
    if (defer) {
        for (auto *helper : std::as_const(d->outputs)) {
            if (helper->outputViewport()->output() == pacingOutput
                && helper->deferFrameDone(surface)) {
                return;
            }
        }
    }
    surface->notifyFrameDone();
}

void WOutputRenderWindow::markSurfaceTexturedForPresentation(WSurface *surface)
{
    Q_D(WOutputRenderWindow);
    if (d->presentation && d->presentationOutput && surface
        && surface->framePacingOutput() == d->presentationOutput
        && !d->paintedSurfaces.contains(surface)) {
        d->paintedSurfaces.append(surface);
    }
}

bool WOutputRenderWindow::tryMoveHardwareCursor(WOutput *output, QQuickItem *cursorItem)
{
    Q_D(WOutputRenderWindow);
    auto *cursor = qobject_cast<WQuickCursor *>(cursorItem);
    for (auto *helper : std::as_const(d->outputs)) {
        if (helper->WOutputHelper::output() != output)
            continue;
        if (cursor && helper->moveHardwareCursor(cursor))
            return true;
        helper->update();
    }
    return false;
}

void WOutputRenderWindow::invalidateOutputContents()
{
    Q_D(WOutputRenderWindow);
    if (d->inRendering)
        d->frameFailed = true;
    for (auto *helper : std::as_const(d->outputs)) {
        helper->markFullDamage();
        helper->needsFullCommit = true;
        if (d->renderEnabled)
            helper->update();
    }
}

void WOutputRenderWindow::setRenderEnabled(bool enabled) {
    Q_D(WOutputRenderWindow);

    if (d->renderEnabled == enabled)
        return;
    d->renderEnabled = enabled;
    invalidateOutputContents();
    if (d->renderEnabled)
        d->requestInspectScene();
}

QList<QPointer<QQuickItem>> WOutputRenderWindow::paintOrderItemList(QQuickItem *root, std::function<bool(QQuickItem*)> filter)
{
    QStack<QQuickItem *> nodes;
    QList<QPointer<QQuickItem>> result;
    nodes.push(root);
    while (!nodes.isEmpty()){
        auto node = nodes.pop();
        if (!node)
            continue;
        if (!filter || filter(node)) {
            result.append(node);
        }
        auto childItems = QQuickItemPrivate::get(node)->paintOrderChildItems();
        for (auto child = childItems.crbegin(); child != childItems.crend(); child++) {
            nodes.push(*child);
        }
    }
    return result;
}

bool WOutputRenderWindow::disableLayers() const
{
    Q_D(const WOutputRenderWindow);
    return d->disableLayers;
}

void WOutputRenderWindow::setDisableLayers(bool newDisableLayers)
{
    Q_D(WOutputRenderWindow);
    if (d->disableLayers == newDisableLayers)
        return;
    d->disableLayers = newDisableLayers;
    d->requestInspectScene();

    Q_EMIT disableLayersChanged();
}

QColor WOutputRenderWindow::damageHighlightColor()
{
    return WRegionHighlightItem::highlightColor();
}

void WOutputRenderWindow::setDamageHighlightColor(const QColor &color)
{
    WRegionHighlightItem::setHighlightColor(color);
}

QColor WOutputRenderWindow::damageHighlightOutlineColor()
{
    return WRegionHighlightItem::outlineColor();
}

void WOutputRenderWindow::setDamageHighlightOutlineColor(const QColor &color)
{
    WRegionHighlightItem::setOutlineColor(color);
}

int WOutputRenderWindow::damageHighlightFadeMs()
{
    return WRegionHighlightItem::fadeOutMs();
}

void WOutputRenderWindow::setDamageHighlightFadeMs(int ms)
{
    WRegionHighlightItem::setFadeOutMs(ms);
}

WOutputRenderWindow::DamageVisual WOutputRenderWindow::damageVisual() const
{
    Q_D(const WOutputRenderWindow);
    return d->damageVisual;
}

void WOutputRenderWindow::setDamageVisual(DamageVisual visual)
{
    Q_D(WOutputRenderWindow);
    if (d->damageVisual == visual)
        return;
    d->damageVisual = visual;

    for (OutputHelper *output : std::as_const(d->outputs))
        output->updateHighlightItem();

    Q_EMIT damageVisualChanged();
}

void WOutputRenderWindow::render(WOutputViewport *output, bool doCommit)
{
    Q_D(WOutputRenderWindow);

    if (!d->renderEnabled)
        return;

    int index = d->indexOfOutputHelper(output);
    Q_ASSERT(index >= 0);

    if (d->inRendering)
        return;

    auto outputHelper = d->outputs.at(index);
    // Explicit renders must process pending scene graph work (for example
    // grabToImage) and draw a frame even when the scene is idle.
    d->sceneGraphNeedsSync = true;
    d->inspectSceneAndScheduleFrames(outputHelper);
    d->doRender(outputHelper, doCommit, true);

    if (d->pendingSceneInspectRequestAfterRender)
        d->requestInspectScene();
}

void WOutputRenderWindow::update(WOutputViewport *output)
{
    Q_D(WOutputRenderWindow);
    int index = d->indexOfOutputHelper(output);
    Q_ASSERT(index >= 0);
    auto outputHelper = d->outputs.at(index);
    outputHelper->update();
}

void WOutputRenderWindow::scheduleFrame(WOutputViewport *output)
{
    Q_D(WOutputRenderWindow);
    int index = d->indexOfOutputHelper(output);
    Q_ASSERT(index >= 0);
    d->outputs.at(index)->scheduleFrame();
}

bool WOutputRenderWindow::switchSoftwareSceneTarget(WBufferRenderer *renderer)
{
    W_D(WOutputRenderWindow);
    if (d->softwareSceneTarget == renderer)
        return false;
    d->softwareSceneTarget = renderer;
    return true;
}

qreal WOutputRenderWindow::width() const
{
    return contentItem()->width();
}

qreal WOutputRenderWindow::height() const
{
    return contentItem()->height();
}

void WOutputRenderWindow::setWidth(qreal arg)
{
    QQuickWindow::setWidth(arg);
    contentItem()->setWidth(arg);
}

void WOutputRenderWindow::setHeight(qreal arg)
{
    QQuickWindow::setHeight(arg);
    contentItem()->setHeight(arg);
}

void WOutputRenderWindow::markItemClipRectDirty(QQuickItem *item)
{
    class MarkItemClipRectDirtyJob : public QRunnable
    {
    public:
        MarkItemClipRectDirtyJob(QQuickItem *item)
            : item(item) { }
        void run() override {
            if (!item)
                return;
            auto d = QQuickItemPrivate::get(item);
            if (auto clip = d->clipNode()) {
                clip->setClipRect(item->clipRect());
                clip->update();
            }
        }
        QPointer<QQuickItem> item;
    };

    // Delay clean the qt rhi textures.
    scheduleRenderJob(new MarkItemClipRectDirtyJob(item),
                      QQuickWindow::AfterSynchronizingStage);
}

void WOutputRenderWindow::classBegin()
{
    Q_D(WOutputRenderWindow);
    d->componentCompleted = false;
}

void WOutputRenderWindow::componentComplete()
{
    Q_D(WOutputRenderWindow);
    d->componentCompleted = true;

    if (d->m_renderer)
        d->init();
}

bool WOutputRenderWindow::event(QEvent *event)
{
    if (QW::RenderWindow::beforeDisposeEventFilter(this, event)) {
        event->accept();
        QW::RenderWindow::afterDisposeEventFilter(this, event);
        return true;
    }

    bool isAccepted = QQuickWindow::event(event);
    if (QW::RenderWindow::afterDisposeEventFilter(this, event))
        return true;

    return isAccepted;
}

bool WOutputRenderWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event->isInputEvent() && watched->isQuickItemType()) {
        auto ie = static_cast<QInputEvent*>(event);
        auto seat = WSeat::fromInputEvent(ie);
        if (!seat) return true;
        if (seat->filterEventBeforeDisposeStage(qobject_cast<QQuickItem*>(watched), ie))
            return true;
    }

    return QQuickWindow::eventFilter(watched, event);
}

WAYLIB_SERVER_END_NAMESPACE

#include "moc_woutputrenderwindow.cpp"

