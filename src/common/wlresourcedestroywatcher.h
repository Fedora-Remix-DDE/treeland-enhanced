// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#pragma once

#include <wayland-server-core.h>

// Keeps a non-owning wl_resource pointer valid-only-while-alive. Protocol
// objects often need to remember a client resource (wl_surface, wl_seat, ...)
// across requests; clearing the pointer from a resource destroy listener
// prevents dereferencing a freed wl_resource after the client destroys it.
class WlResourceDestroyWatcher
{
public:
    explicit WlResourceDestroyWatcher(wl_resource *resource = nullptr)
        : m_resource(resource)
    {
        wl_list_init(&m_listener.link);
        m_listener.notify = &WlResourceDestroyWatcher::handleDestroyed;
        if (m_resource)
            wl_resource_add_destroy_listener(m_resource, &m_listener);
    }

    ~WlResourceDestroyWatcher()
    {
        detach();
    }

    WlResourceDestroyWatcher(const WlResourceDestroyWatcher &) = delete;
    WlResourceDestroyWatcher &operator=(const WlResourceDestroyWatcher &) = delete;
    WlResourceDestroyWatcher(WlResourceDestroyWatcher &&) = delete;
    WlResourceDestroyWatcher &operator=(WlResourceDestroyWatcher &&) = delete;

    wl_resource *resource() const { return m_resource; }

private:
    static void handleDestroyed(struct wl_listener *listener, void *)
    {
        WlResourceDestroyWatcher *self = wl_container_of(listener, self, m_listener);
        self->detach();
    }

    void detach()
    {
        wl_list_remove(&m_listener.link);
        wl_list_init(&m_listener.link);
        m_resource = nullptr;
    }

    struct wl_listener m_listener = {};
    wl_resource *m_resource = nullptr;
};
