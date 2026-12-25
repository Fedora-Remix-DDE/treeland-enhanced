// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "wallpapersurface.h"
#include "common/wlresourcedestroywatcher.h"
#include "wallpapershellinterfacev1.h"
#include "qwayland-server-treeland-wallpaper-shell-unstable-v1.h"

#include <wlr_all.h>

namespace {

// The wallpaper surface protocol object owns the wallpaper role. Clients must
// destroy the role object before the wl_surface; wlroots rejects destroying a
// surfaced role object first with WL_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT.
const wlr_surface_role wallpaperSurfaceRole = {
    .name = "treeland_wallpaper_surface_v1",
    .no_object = false,
    .client_commit = nullptr,
    .commit = nullptr,
    .map = nullptr,
    .unmap = nullptr,
    .destroy = nullptr,
};

} // namespace

static QList<TreelandWallpaperSurfaceInterfaceV1 *> s_wallpaperSurfaces;

class TreelandWallpaperShellInterfaceV1Private : public QtWaylandServer::treeland_wallpaper_shell_v1
{
public:
    TreelandWallpaperShellInterfaceV1Private(TreelandWallpaperShellInterfaceV1 *_q);
    wl_global *global() const;

    TreelandWallpaperShellInterfaceV1 *q = nullptr;
    QList<QString> producedWallpapers;

protected:
    void destroy(Resource *resource) override;
    void get_treeland_wallpaper_surface(Resource *resource,
                                        uint32_t id,
                                        struct ::wl_resource *surface,
                                        const QString &file_source) override;
};

TreelandWallpaperShellInterfaceV1Private::TreelandWallpaperShellInterfaceV1Private(TreelandWallpaperShellInterfaceV1 *_q)
    : QtWaylandServer::treeland_wallpaper_shell_v1()
    , q(_q)
{
}

wl_global *TreelandWallpaperShellInterfaceV1Private::global() const
{
    return m_global;
}

void TreelandWallpaperShellInterfaceV1Private::destroy(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void TreelandWallpaperShellInterfaceV1Private::get_treeland_wallpaper_surface(Resource *resource,
                                                                              uint32_t id,
                                                                              wl_resource *surface,
                                                                              const QString &file_source)
{
    if (!surface) {
        wl_resource_post_error(resource->handle, 0, "surface resource is NULL!");
        return;
    }

    wl_resource *surfaceResource = wl_resource_create(resource->client(),
                                                      &treeland_wallpaper_surface_v1_interface,
                                                      resource->version(),
                                                      id);
    if (!surfaceResource) {
        wl_client_post_no_memory(resource->client());
        return;
    }

    wlr_surface *wlrSurface = wlr_surface_from_resource(surface);
    if (!wlr_surface_set_role(wlrSurface, &wallpaperSurfaceRole, resource->handle, 0)) {
        wl_resource_destroy(surfaceResource);
        return;
    }
    wlr_surface_set_role_object(wlrSurface, surfaceResource);

    auto wallpaperSurface = new TreelandWallpaperSurfaceInterfaceV1(surface, file_source, surfaceResource);
    producedWallpapers.append(file_source);
    s_wallpaperSurfaces.append(wallpaperSurface);

    QObject::connect(wallpaperSurface, &TreelandWallpaperSurfaceInterfaceV1::beforeDestroy, [wallpaperSurface, this]() {
        s_wallpaperSurfaces.removeOne(wallpaperSurface);
        producedWallpapers.removeOne(wallpaperSurface->source());
    });

    Q_EMIT q->wallpaperSurfaceAdded(wallpaperSurface);
}

TreelandWallpaperShellInterfaceV1::TreelandWallpaperShellInterfaceV1(QObject *parent)
    : QObject(parent)
    , d(new TreelandWallpaperShellInterfaceV1Private(this))
{
}

QList<QString> TreelandWallpaperShellInterfaceV1::producedWallpapers() const
{
    return d->producedWallpapers;
}

TreelandWallpaperShellInterfaceV1::~TreelandWallpaperShellInterfaceV1() = default;

void TreelandWallpaperShellInterfaceV1::create(WServer *server)
{
    d->init(server->handle(), InterfaceVersion);
}

void TreelandWallpaperShellInterfaceV1::destroy([[maybe_unused]] WServer *server)
{
    d->globalRemove();
}

wl_global *TreelandWallpaperShellInterfaceV1::global() const
{
    return d->global();
}

QByteArrayView TreelandWallpaperShellInterfaceV1::interfaceName() const
{
    return d->interfaceName();
}

class TreelandWallpaperSurfaceInterfaceV1Private : public QtWaylandServer::treeland_wallpaper_surface_v1
{
public:
    TreelandWallpaperSurfaceInterfaceV1Private(TreelandWallpaperSurfaceInterfaceV1 *_q,
                                               const QString &source,
                                               wl_resource *surface,
                                               wl_resource *_resource);

    TreelandWallpaperSurfaceInterfaceV1 *q;
    WlResourceDestroyWatcher surfaceWatcher;
    wl_resource *resource = nullptr;
    WallpaperSurface *surface = nullptr;
    QString wallpaperSource;
    bool wallpaperReady = false;

protected:
    void destroy_resource(Resource *resource) override;
    void destroy(Resource *resource) override;
    void source_failed(Resource *resource,
                                                     uint32_t error) override;
    void ready(Resource *resource) override;
};

TreelandWallpaperSurfaceInterfaceV1Private::TreelandWallpaperSurfaceInterfaceV1Private(TreelandWallpaperSurfaceInterfaceV1 *_q,
                                                                                       const QString &source,
                                                                                       wl_resource *surface,
                                                                                       wl_resource *_resource)
    : QtWaylandServer::treeland_wallpaper_surface_v1(_resource)
    , q(_q)
    , surfaceWatcher(surface)
    , resource(_resource)
    , wallpaperSource(source)
{
}

void TreelandWallpaperSurfaceInterfaceV1Private::destroy_resource([[maybe_unused]] Resource *resource)
{
    Q_EMIT q->beforeDestroy();
    delete q;
}

void TreelandWallpaperSurfaceInterfaceV1Private::destroy(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void TreelandWallpaperSurfaceInterfaceV1Private::source_failed([[maybe_unused]] Resource *resource,
                                                               uint32_t error)
{
    Q_EMIT q->failed(error);
}

void TreelandWallpaperSurfaceInterfaceV1Private::ready([[maybe_unused]] Resource *resource)
{
    if (wallpaperReady) {
        return;
    }

    WSurface *surface = q->wSurface();
    if (!surface)
        return;

    const auto markReady = [this] {
        wallpaperReady = true;
        Q_EMIT q->ready();
    };

    if (surface->mapped() || !surface->bufferSize().isEmpty()) {
        markReady();
    } else {
        QObject::connect(surface, &WSurface::commit, q, [markReady](quint32) {
            markReady();
        }, Qt::SingleShotConnection);
    }
}

TreelandWallpaperSurfaceInterfaceV1::~TreelandWallpaperSurfaceInterfaceV1()
{
    // Owner rule: this object created the WallpaperSurface, release it (no
    // QObject parent anymore).
    delete d->surface;
}

WSurface *TreelandWallpaperSurfaceInterfaceV1::wSurface() const
{
    wl_resource *surfaceResource = d->surfaceWatcher.resource();
    if (!surfaceResource)
        return nullptr;
    return WSurface::fromHandle(wlr_surface_from_resource(surfaceResource));
}

QString TreelandWallpaperSurfaceInterfaceV1::source() const
{
    return d->wallpaperSource;
}

wl_client *TreelandWallpaperSurfaceInterfaceV1::client()
{
    return d->resource->client;
}

wl_resource *TreelandWallpaperSurfaceInterfaceV1::surfaceResource()
{
    return d->surfaceWatcher.resource();
}

TreelandWallpaperSurfaceInterfaceV1 *TreelandWallpaperSurfaceInterfaceV1::get(WSurface *surface)
{
    for (TreelandWallpaperSurfaceInterfaceV1 *surfaceInterface : std::as_const(s_wallpaperSurfaces)) {
        if (surfaceInterface->wSurface() == surface) {
            return surfaceInterface;
        }
    }

    return nullptr;
}

TreelandWallpaperSurfaceInterfaceV1 *TreelandWallpaperSurfaceInterfaceV1::get(const QString &source)
{
    for (TreelandWallpaperSurfaceInterfaceV1 *surfaceInterface : std::as_const(s_wallpaperSurfaces)) {
        if (surfaceInterface->source() == source) {
            return surfaceInterface;
        }
    }

    return nullptr;
}

void TreelandWallpaperSurfaceInterfaceV1::setPlay(bool value)
{
    if (value) {
        d->send_play();
    } else {
        d->send_pause();
    }
}

void TreelandWallpaperSurfaceInterfaceV1::slowDown(uint32_t duration)
{
    d->send_slow_down(duration);
}

bool TreelandWallpaperSurfaceInterfaceV1::wallpaperReady()
{
    return d->wallpaperReady;
}

TreelandWallpaperSurfaceInterfaceV1::TreelandWallpaperSurfaceInterfaceV1(wl_resource *surface,
                                                                         const QString &source,
                                                                         wl_resource *resource)
    : d(new TreelandWallpaperSurfaceInterfaceV1Private(this, source, surface, resource))
{
    d->surface = new WallpaperSurface(this);
}
