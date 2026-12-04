// Copyright (C) 2023-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#pragma once

#include <wlr_fwd.h>
#include <wglobal.h>

#include <QByteArray>
#include <QObject>
#include <QQuickRenderTarget>
#include <QSGRendererInterface>
#include <QString>

#include <functional>
#include <memory>

QT_BEGIN_NAMESPACE
class QQuickRenderControl;
class QSGTexture;
class QSGPlainTexture;
class QRhi;
class QRhiRenderTarget;
class QRhiRenderPassDescriptor;
class QRhiTexture;
class QRhiTextureRenderTarget;
class QRhiCommandBuffer;
QT_END_NAMESPACE

struct wlr_drm_syncobj_timeline;

WAYLIB_SERVER_BEGIN_NAMESPACE

class WRenderHelperPrivate;
class WAYLIB_SERVER_EXPORT WRenderHelper : public QObject, public WObject
{
    Q_OBJECT
    Q_PROPERTY(QSize size READ size WRITE setSize NOTIFY sizeChanged FINAL)
    W_DECLARE_PRIVATE(WRenderHelper)

public:
    explicit WRenderHelper(wlr_renderer *renderer, QObject *parent = nullptr);

    QSize size() const;
    void setSize(const QSize &size);

    static QSGRendererInterface::GraphicsApi getGraphicsApi(QQuickRenderControl *rc);
    static QSGRendererInterface::GraphicsApi getGraphicsApi();
    // Drop the cached result of getGraphicsApi(). setupRendererBackend() calls
    // this before changing the Qt graphics API so callers that queried the
    // default earlier (tests, embedders) cannot keep a stale backend.
    static void resetGraphicsApiCache();
    static bool hasVulkanSupport();
    static bool isVulkanRenderer(wlr_renderer *renderer);
    static const wlr_drm_format_set *renderFormats(wlr_renderer *renderer);

    // Result of setupRendererBackend(), reported once by the compositor after
    // backend selection and before the real backend is created.
    struct RendererBackendInfo {
        QSGRendererInterface::GraphicsApi api = QSGRendererInterface::Unknown;
        bool userSpecified = false;
        QByteArray requestedBackend;
        QString reason;
        QString deviceName;
        quint32 apiVersion = 0;
        quint32 driverVersion = 0;
    };
    static const RendererBackendInfo &rendererBackendInfo();

    static wlr_buffer *toBuffer(wlr_renderer *renderer, QSGTexture *texture, QSGRendererInterface::GraphicsApi api);

    // Opaque handle to an internal BufferData. Becomes null when the buffer
    // is destroyed (similar to QPointer).
    class WAYLIB_SERVER_EXPORT RenderTarget {
    public:
        RenderTarget();
        RenderTarget(const RenderTarget &);
        RenderTarget &operator=(const RenderTarget &);
        ~RenderTarget();

        bool isNull() const;
        QQuickRenderTarget rt() const;
        wlr_buffer *buffer() const;
        bool colorPreserved() const;

    private:
        friend class WRenderHelper;
        class Private;
        Private *d = nullptr;
    };

    RenderTarget acquireRenderTarget(QQuickRenderControl *rc, wlr_buffer *buffer,
                                     WGlobal::ColorLoadPolicy mode = WGlobal::ColorLoadPolicy::DontCare,
                                     bool useVulkanBackdrop = false,
                                     bool withDepthStencil = true,
                                     bool retainBuffer = false);
    QQuickRenderTarget preserveRenderTarget(wlr_buffer *buffer,
                                            bool useVulkanBackdrop = false) const;
    QQuickRenderTarget vulkanBackdropResumeRenderTarget(wlr_buffer *buffer) const;
    // Retire every BufferData cached for this renderer. Call this whenever the
    // output/layer swapchain is replaced: the QRhi wrappers must be destroyed
    // before the old swapchain's VkImages are destroyed, so QRhi's deferred
    // image-view release is queued while the wlroots buffer is still alive.
    void invalidateRenderBuffers();
    void cleanupRetiredRenderResources(bool force = false);
    RenderTarget lastRenderTarget() const;
#ifdef ENABLE_VULKAN_RENDER
    // Record wlroots render_buffer acquire before the Qt RHI pass.
    bool prepareVulkanRenderTarget(QQuickRenderControl *rc, QRhiCommandBuffer *cb, const RenderTarget &rt);
#endif
    // Finish the renderer specific work after the Qt RHI pass, without waiting for the GPU.
    bool finishRenderTarget(QQuickRenderControl *rc, QRhiCommandBuffer *cb, const RenderTarget &rt);
    static wlr_renderer *createRenderer(wlr_backend *backend);
    static wlr_renderer *createRenderer(wlr_backend *backend, QSGRendererInterface::GraphicsApi api);

    static void setupRendererBackend(wlr_backend *testBackend = nullptr);
    static QSGRendererInterface::GraphicsApi probe(wlr_backend *testBackend,
                                                   const QList<QSGRendererInterface::GraphicsApi> &apiList);

    static bool makeTexture(QRhi *rhi, wlr_texture *handle, QSGPlainTexture *texture,
                            bool forceVulkanShaderReadOnlyLayout = false);
    // Update an existing exact-view Vulkan QRhiTexture wrapper to wrap a new
    // wlroots image without changing the QRhiTexture pointer. Only succeeds if
    // the carrier format and size still match, so callers can fall back to
    // makeTexture() for resizes/format changes. On success the old image view
    // handle and the frame slot that last used it are returned so the caller
    // can destroy that view after the slot fence and retire the previous
    // owner buffer/texture with it.
    static bool updateVulkanTexture(QRhi *rhi, QRhiTexture *texture,
                                    wlr_texture *handle,
                                    bool forceVulkanShaderReadOnlyLayout,
                                    quintptr *oldImageView,
                                    int *oldFrameSlot);
    // Build a destruction callback for a Vulkan image view created by the
    // exact-format bridge. The callback must run while its VkDevice is alive.
    static std::function<void()> makeVulkanImageViewDestroyer(QRhi *rhi,
                                                              quintptr imageView);
    static bool prepareTextureForSampling(QQuickRenderControl *rc,
                                          wlr_renderer *renderer,
                                          wlr_texture *texture,
                                          wlr_buffer *sampledBuffer,
                                          const char *purpose);
    static bool finishTextureSampling(QQuickRenderControl *rc,
                                      wlr_renderer *renderer,
                                      wlr_texture *texture,
                                      const char *purpose);
    static void markBufferContentDirty(wlr_renderer *renderer, wlr_buffer *buffer);
    static bool beginTextureSyncBatch(QQuickRenderControl *rc,
                                      wlr_renderer *renderer,
                                      bool verifyQueue);
    static bool flushTextureSyncBatch(wlr_renderer *renderer);
    static void abortTextureSyncBatch(wlr_renderer *renderer);
    static bool beginTextureBarrierBatch(wlr_renderer *renderer,
                                         bool release);
    static bool flushTextureBarrierBatch(QQuickRenderControl *rc,
                                         wlr_renderer *renderer,
                                         const char *purpose);
    static void abortTextureBarrierBatch(wlr_renderer *renderer);
    static void setStageAsyncEnabled(wlr_renderer *renderer,
                                     bool enabled);
    static bool restrictVulkanTextureFormats(wlr_renderer *renderer);
    static void resetVulkanFrameAliasLists(wlr_renderer *renderer);
    // Build a render-pass descriptor for a render target that Waylib does not
    // create itself (for example the blitter's rotation scratch target), with
    // the same canonical dependency every Waylib-owned target uses. Qt's
    // pipeline cache is shared per QSGRenderContext and does not include
    // subpass dependencies in its key, so a target that keeps Qt's empty
    // dependency list can end up binding a VkPipeline baked for a different
    // dependency set (VUID-vkCmdDraw-renderPass-02684). Returns Qt's plain
    // descriptor on non-Vulkan backends.
    static std::unique_ptr<QRhiRenderPassDescriptor> newCompatibleRenderPassDescriptor(
        QRhiTextureRenderTarget *renderTarget, const QByteArray &targetName);
    // Register a QRhi cleanup callback that force-releases every
    // Buffer/Texture/RenderBuffer QRhiResource still owned by the QRhi when
    // it is destroyed, before its Vulkan allocator is torn down. Objects
    // outside of waylib's control (client QML items, scenegraph caches) that
    // outlive a QQuickRenderControl would otherwise leak VMA memory and hit
    // the vmaDestroyAllocator "Some allocations were not freed" assertion.
    // No-op for non-Vulkan backends; \a key only deduplicates registrations.
    static void addVulkanTeardownSweep(QRhi *rhi, const void *key);

    // Resource destruction must follow the frame slot whose submission last
    // used the resource. On Qt 6.12, endOffscreenFrame() does not wait for the
    // GPU unless a readback was requested, and QRhi still defers native
    // image-view release to the next executeDeferredReleases(). Keeping
    // wlroots textures and buffers until that point is required. A cleanup retired while a
    // frame is recording is attached to the current slot and drained after the
    // next beginOffscreenFrame() that waits the same slot; one retired after
    // endOffscreenFrame() is attached to the slot that just ended. In both
    // cases QRhi's own executeDeferredReleases() has already run before the
    // callback, so native image views are gone before wlroots textures and
    // buffers are released.
    static void beginVulkanFrame(QRhi *rhi);
    static void endVulkanFrame(QRhi *rhi);
    // Frame slot whose submission last sampled \a texture, or -1 when the
    // texture never reached a recorded QRhi pass. The QVkTexture destructor
    // queues its native image-view release for this slot, so external
    // wlroots resources must retire in the same slot after
    // executeDeferredReleases() has run.
    static int vulkanTextureLastActiveFrameSlot(QRhi *rhi,
                                                const QRhiTexture *texture);
    // Retire \a cleanup in an explicit Vulkan frame slot. A negative or
    // out-of-range slot falls back to the slot that QRhi will use next, which
    // is the first moment a never-used texture's deferred release can run.
    // deviceResource marks callbacks that touch the VkDevice directly (for
    // example destroying an image view that we replaced in place); those run
    // before QRhi destroys the device even during QRhi teardown.
    static void retireVulkanResourceAtSlot(QRhi *rhi, int slot,
                                           std::function<void()> cleanup,
                                           bool deviceResource = false);
    static void retireVulkanResource(QRhi *rhi, std::function<void()> cleanup);
    static void retireVulkanResourceAfterFrame(QRhi *rhi,
                                               std::function<void()> cleanup);
    // Wait the device queue, let QRhi release its deferred native objects and
    // run every remaining wlroots-side cleanup. Used by the render-window
    // destructor before the QQuickRenderControl destroys the QRhi.
    static void finishVulkanRetirements(QRhi *rhi);
    // Run wlroots-side cleanups that had to be parked while QRhi was inside
    // its own runCleanup() (destroying a BufferData there would remove a keyed
    // cleanup callback from the QHash being iterated). Safe only after QRhi is
    // gone.
    static void flushDeferredVulkanCleanups();

    // Per-frame scanout fence. The compositor submits a VkSemaphore with the
    // Qt Quick offscreen frame, exports it as a sync_file and imports it into a
    // wlroots DRM timeline. Output commits then wait on that timeline instead
    // of blocking the CPU in QRhi::finish().
    static bool ensureVulkanFrameFence(QRhi *rhi, wlr_renderer *renderer);
    static bool beginVulkanFrameFence(QRhi *rhi);
    static bool prepareVulkanFrameFenceSubmit(QRhi *rhi);
    static bool importVulkanFrameFence(QRhi *rhi);
    static bool vulkanFrameFenceReady(QRhi *rhi);
    // Stop creating new frame fences without destroying resources that may
    // still be referenced by an in-flight submission. resetVulkanFrameFence()
    // performs the final teardown after the queue is idle.
    static void disableVulkanFrameFence(QRhi *rhi);
    static QByteArray vulkanFrameFenceDeviceName(QRhi *rhi);
    static bool lastVulkanFrameFence(QRhi *rhi,
                                     wlr_drm_syncobj_timeline **timeline,
                                     quint64 *point);
    // Already-signalled point used by wlr_output_test_state() so libliftoff
    // checks the IN_FENCE_FD capability of layer/cursor planes before the
    // compositor decides which layers need software composition.
    static bool vulkanFrameFenceProbe(QRhi *rhi,
                                      wlr_drm_syncobj_timeline **timeline,
                                      quint64 *point);
    static void resetVulkanFrameFence(QRhi *rhi);

    struct TextureEntry {
        wlr_buffer *buffer;
        wlr_texture *texture;
        QRhiTexture *rhiTexture;
    };
    static TextureEntry newTexture(wlr_allocator *allocator,
                                   wlr_renderer *renderer,
                                   uint32_t drmFormat, uint64_t drmModifier,
                                   QRhi *rhi, const QSize &size,
                                   int rhiFormat, int rhiFlags);
    static TextureEntry newTextureLike(wlr_allocator *allocator,
                                       wlr_renderer *renderer,
                                       QRhiTexture *texture, QRhi *rhi, int rhiFlags);
    static wlr_buffer *lookupBuffer(const QRhiRenderTarget *rt);
    static wlr_buffer *lookupBuffer(const QRhiTexture *texture);
    // Direct backdrop sampling requires an imported image with sampled usage.
    static bool canSampleRenderBuffer(const QRhiTexture *texture);
    static int renderBufferVkFormat(const QRhiTexture *texture);
    // False when WAYLIB_VULKAN_DIRECT_BACKDROP=0. It gates both the wlroots
    // sampled-usage opt-in and the direct backdrop path, so disabling it also
    // removes the extra VkImage usage from every output buffer.
    static bool vulkanDirectBackdropEnabled();

Q_SIGNALS:
    void sizeChanged();
};

WAYLIB_SERVER_END_NAMESPACE
