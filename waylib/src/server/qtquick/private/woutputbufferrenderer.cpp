// Copyright (C) 2023-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "woutputbufferrenderer_p.h"
#include "wayliblogging.h"
#include "woutput.h"
#include "woutputhelper.h"
#include "woutputrenderwindow.h"
#include "woutputviewport.h"

#include <xf86drm.h>
#include <wlr_all.h>

WAYLIB_SERVER_BEGIN_NAMESPACE

WOutputBufferRenderer::~WOutputBufferRenderer()
{
    retireSwapchain(m_swapchain.release());
}

bool WOutputBufferRenderer::configureSwapchain(const QSize &targetSize, uint32_t format,
                                               RenderFlags flags)
{
    if (flags.testFlag(RenderFlag::DontConfigureSwapchain)) {
        auto renderFormat = pickFormat(output()->renderer(), format);
        if (!renderFormat) {
            qCWarning(lcWlBufferRenderer, "wlr_renderer doesn't support format 0x%s", drmGetFormatName(format));
            return false;
        }

        if (!m_swapchain || QSize(m_swapchain->width, m_swapchain->height) != targetSize
            || m_swapchain->format.format != renderFormat->format) {
            auto *sc = wlr_swapchain_create(output()->allocator(), targetSize.width(),
                                             targetSize.height(), renderFormat);
            if (!sc) {
                qCWarning(lcWlBufferRenderer) << "Failed to create swapchain for" << output()->name()
                                              << "with size" << targetSize << "and format" << Qt::hex << format;
                return false;
            }
            auto *replaced = m_swapchain.release();
            m_swapchain.reset(sc);
            retireSwapchain(replaced);
        }
    } else {
        wlr_swapchain *sc = m_swapchain.release();
        wlr_swapchain *replaced = nullptr;
        auto *renderWindow = qobject_cast<WOutputRenderWindow *>(window());
        WOutputHelper::ExtraState pending = nullptr;
        if (renderWindow) {
            if (auto *viewport = qobject_cast<WOutputViewport *>(parentItem())) {
                if (auto *helper = renderWindow->getOutputHelper(viewport))
                    pending = helper->extraState();
            }
        }
        const bool ok = output()->configurePrimarySwapchain(targetSize, format, &sc,
                                                             !flags.testFlag(DontTestSwapchain),
                                                             &replaced, pending.get());
        if (!ok) {
            m_swapchain.reset(sc);
            return false;
        }
        m_swapchain.reset(sc);
        retireSwapchain(replaced);
    }

    return true;
}

WAYLIB_SERVER_END_NAMESPACE
