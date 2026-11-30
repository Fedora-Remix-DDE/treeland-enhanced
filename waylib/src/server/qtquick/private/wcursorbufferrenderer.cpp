// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "wcursorbufferrenderer_p.h"
#include "wayliblogging.h"
#include "woutput.h"

#include <drm_fourcc.h>
#include <wlr_all.h>

WAYLIB_SERVER_BEGIN_NAMESPACE

bool WCursorBufferRenderer::prepareSoftwareCapture(WOutput *output, const QSize &size,
                                                   WCursorBufferRenderer *renderer)
{
    auto *format = pickFormat(output->renderer(), DRM_FORMAT_ARGB8888);
    if (!format) {
        qCWarning(lcWlBufferRenderer) << "Failed to select ARGB8888 for software cursor capture on"
                                      << output->name() << "with size" << size;
        return false;
    }

    auto &chain = output->handle()->cursor_swapchain;
    if (chain && chain->width == size.width() && chain->height == size.height()
        && chain->format.format == format->format)
        return true;

    auto *replacement = wlr_swapchain_create(output->allocator(), size.width(), size.height(), format);
    if (!replacement) {
        qCWarning(lcWlBufferRenderer) << "Failed to create ARGB8888 swapchain for software cursor capture on"
                                      << output->name() << "with size" << size;
        return false;
    }

    auto *old = chain;
    chain = replacement;
    if (renderer)
        renderer->retireSwapchain(old);
    else
        retireSwapchain(output->attachedWindow(), old);

    return true;
}

bool WCursorBufferRenderer::configureCursorSwapchain(WOutput *output, const QSize &size,
                                                     uint32_t format, WCursorBufferRenderer *renderer)
{
    auto &chain = output->handle()->cursor_swapchain;
    wlr_swapchain *replaced = nullptr;
    if (!output->configureCursorSwapchain(size, format, &chain, &replaced))
        return false;

    if (renderer)
        renderer->retireSwapchain(replaced);
    else
        retireSwapchain(output->attachedWindow(), replaced);

    return true;
}

wlr_swapchain *WCursorBufferRenderer::swapchain() const
{
    return output()->handle()->cursor_swapchain;
}

bool WCursorBufferRenderer::configureSwapchain(const QSize &size, uint32_t format, RenderFlags)
{
    return configureCursorSwapchain(output(), size, format, this);
}

WAYLIB_SERVER_END_NAMESPACE
