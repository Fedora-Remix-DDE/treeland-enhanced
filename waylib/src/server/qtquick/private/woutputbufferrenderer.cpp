// Copyright (C) 2023-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "woutputbufferrenderer_p.h"
#include "wayliblogging.h"
#include "woutput.h"
#include "woutputhelper.h"
#include "woutputrenderwindow.h"
#include "woutputviewport.h"
#include "wrenderhelper.h"
#include "wsgbatchrenderer_p.h"
#include "wsgdamagetracker_p.h"

#include <wlr_all.h>

#include <private/qquickwindow_p.h>

#include <drm_fourcc.h>
#include <xf86drm.h>

WAYLIB_SERVER_BEGIN_NAMESPACE

static const wlr_drm_format *pickFormat(wlr_renderer *renderer, uint32_t format)
{
    auto r = renderer;
    if (!r->impl->get_render_formats) {
        return nullptr;
    }
    const wlr_drm_format_set *format_set = r->impl->get_render_formats(r);
    if (!format_set)
        return nullptr;

    return wlr_drm_format_set_get(format_set, format);
}

WOutputBufferRenderer::WOutputBufferRenderer(QQuickItem *parent)
    : WBufferRenderer(parent)
{
}

WOutputBufferRenderer::~WOutputBufferRenderer()
{
    retireSwapchain(m_swapchain.release());
}

void WOutputBufferRenderer::retireSwapchain(wlr_swapchain *swapchain)
{
    if (!swapchain)
        return;

    invalidateRenderBuffers();
    std::shared_ptr<wlr_swapchain> retired(swapchain, wlr_swapchain_destroy);
    if (window() && window()->rhi() && window()->rhi()->backend() == QRhi::Vulkan)
        WRenderHelper::retireVulkanResource(window()->rhi(), [retired] {});
}

const wlr_damage_ring *WOutputBufferRenderer::damageRing() const
{
    return m_damageRing.get();
}

wlr_damage_ring *WOutputBufferRenderer::damageRing()
{
    return m_damageRing.get();
}

wlr_buffer *WOutputBufferRenderer::render(uint32_t format, RenderFlags flags,
                                          WGlobal::ColorLoadPolicy mode)
{
    Q_ASSERT(output());

    auto viewport = this->viewport().lock();
    const QSize targetSize = pixelSize();
    if (!viewport || targetSize.isEmpty())
        return nullptr;

    if (!isDirty() && lastBuffer() && !flags.testFlag(RenderFlag::ForceRender)) {
        auto *d = static_cast<WBufferRendererPrivate *>(QQuickItemPrivate::get(this));
        // Reuse the last buffer as this cycle's current buffer. It carries no
        // new flush damage, so commit sends a full-damage hint for it.
        d->lastFlushRegion.clear();
        d->lastRenderRegion.clear();
        d->state.target.reset(lastBuffer());
        return lastBuffer();
    }

    auto wd = QQuickWindowPrivate::get(window());
    if (!wd || !wd->context)
        return nullptr;

    ensureRenderer(wd->context);

    const uint32_t previousFormat = m_swapchain ? m_swapchain->format.format : DRM_FORMAT_INVALID;
    const auto *previousSwapchain = m_swapchain.get();
    wlr_swapchain *replaced = nullptr;

    // configure swapchain
    if (flags.testFlag(RenderFlag::DontConfigureSwapchain)) {
        auto renderFormat = pickFormat(output()->renderer(), format);
        if (!renderFormat) {
            qCWarning(lcWlBufferRenderer, "wlr_renderer doesn't support format 0x%s", drmGetFormatName(format));
            return nullptr;
        }

        if (!m_swapchain || QSize(m_swapchain->width, m_swapchain->height) != targetSize
            || m_swapchain->format.format != renderFormat->format) {
            auto *sc = wlr_swapchain_create(output()->allocator(), targetSize.width(),
                                             targetSize.height(), renderFormat);
            if (!sc)
                return nullptr;
            replaced = m_swapchain.release();
            m_swapchain.reset(sc);
        }
    } else if (flags.testFlag(RenderFlag::UseCursorFormats)) {
        // The configure helpers take a wlr_swapchain**; hand ownership out
        // temporarily and take it back (possibly a new swapchain) afterwards.
        wlr_swapchain *sc = m_swapchain.release();
        bool ok = output()->configureCursorSwapchain(targetSize, format, &sc, &replaced);
        if (!ok) {
            m_swapchain.reset(sc);
            return nullptr;
        }
        m_swapchain.reset(sc);
    } else {
        wlr_swapchain *sc = m_swapchain.release();
        auto *renderWindow = qobject_cast<WOutputRenderWindow *>(window());
        WOutputHelper::ExtraState pending = nullptr;
        if (renderWindow) {
            if (auto *viewport = qobject_cast<WOutputViewport *>(parentItem())) {
                if (auto *helper = renderWindow->getOutputHelper(viewport))
                    pending = helper->extraState();
            }
        }
        bool ok = output()->configurePrimarySwapchain(targetSize, format, &sc,
                                                       !flags.testFlag(DontTestSwapchain),
                                                       &replaced, pending.get());
        if (!ok) {
            m_swapchain.reset(sc);
            return nullptr;
        }
        m_swapchain.reset(sc);
    }
    retireSwapchain(replaced);
    if (m_swapchain.get() != previousSwapchain || m_swapchain->format.format != previousFormat)
        markFullDamage();

    // TODO: Support scanout buffer of wlr_surface(from WSurfaceItem)
    WBufferUnlockPtr buffer(wlr_swapchain_acquire(m_swapchain.get()));
    if (!buffer)
        return nullptr;

    if (!beginRender(buffer.get(), mode))
        return nullptr;

    // A transform or buffer-age transition invalidates every pixel, including
    // areas not covered by scene geometry. Do not retain stale swapchain pixels.
    WPixmanRegion ageDamage;
    wlr_damage_ring_rotate_buffer(m_damageRing.get(), buffer.get(), ageDamage);
    if (!render(WDamageRegion(ageDamage))) {
        wlr_damage_ring_add_whole(m_damageRing.get());
        WBufferRenderer::endRender();
        return nullptr;
    }

    return buffer.get();
}

void WOutputBufferRenderer::endRender()
{
    const bool rendered = currentBuffer();
    // Feed this frame's flush back into the ring so the next use of that
    // swapchain buffer knows it must be repainted. The ring is in buffer
    // pixels; the renderer reports scene coordinates.
    if (rendered) {
        const auto &flush = lastFlushRegion();
        if (flush.isFull) {
            wlr_damage_ring_add_whole(m_damageRing.get());
        } else {
            WPixmanRegion bufferDamage = flush.region.mappedOuter(sceneToBufferTransform());
            bufferDamage &= QRect(QPoint(), pixelSize());
            if (!bufferDamage.isEmpty())
                wlr_damage_ring_add(m_damageRing.get(), bufferDamage);
        }
    }

    WBufferRenderer::endRender();
}

WAYLIB_SERVER_END_NAMESPACE

#include "moc_woutputbufferrenderer_p.cpp"
