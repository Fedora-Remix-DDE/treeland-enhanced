// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#pragma once

#include "wsgdamagenode_p.h"
#include "wsgviewport_p.h"
#include <wglobal.h>
#include <QList>
#include <memory>

WAYLIB_SERVER_BEGIN_NAMESPACE

class WAYLIB_SERVER_EXPORT WSGDamageTracker
{
public:
    WSGDamageTracker() = default;
    explicit WSGDamageTracker(WSGDamageNode *root);
    ~WSGDamageTracker();

    void setRoot(WSGDamageNode *root);
    WSGDamageNode *root() const;

    // Idempotent: an already registered viewport is kept, and the return value
    // says whether this call added it. Callers use that to run one-time setup
    // (e.g. the full frame after enabling tracking) exactly once.
    bool addViewport(const std::shared_ptr<WSGViewport> &viewport);
    void removeViewport(WSGViewport *viewport);
    // Walks the dirty tree, copies scene damage into every registered
    // non-full viewport, then unlocks so the next commit() can settle
    // new dirty. Mapping to a specific buffer happens at draw time.
    void commit();

    // Marks every registered viewport full. An unknown-extent request cannot
    // be expressed as scene damage, so it has to wake the outputs directly.
    void markViewportsFull();

    // Visible backdrop sample rects in scene coordinates. Kept as plain rects
    // for diagnostics/tests and the non-Vulkan legacy path.
    const QList<QRect> &visibleBackdropSamples() const
    {
        return m_backdropSamples;
    }

    // Same samples with their owning damage node, used by the Vulkan renderer
    // to check whether a cached snapshot still matches the current revision.
    const QList<WSGBackdropSample> &visibleBackdropSampleRecords() const
    {
        return m_backdropSampleRecords;
    }

private:
    void settle();

    WSGDamageNode *m_root = nullptr;
    WPixmanRegion m_damage;
    QList<QRect> m_backdropSamples;
    QList<WSGBackdropSample> m_backdropSampleRecords;
    QList<std::weak_ptr<WSGViewport>> m_viewports;
};

WAYLIB_SERVER_END_NAMESPACE
