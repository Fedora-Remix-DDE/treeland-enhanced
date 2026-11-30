// Copyright (C) 2023-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "winputmethodhelper.h"
#include "wtextinputv3_p.h"
#include "wtextinputv1_p.h"
#include "wtextinputv2_p.h"
#include "wtextinput_p.h"
#include "winputmethodv2_p.h"
#include "wvirtualkeyboardv1_p.h"
#include "winputpopupsurface.h"
#include "wseat.h"
#include "wsurface.h"
#include "private/wglobal_p.h"
#include "wscoplistener.h"
#include "wayliblogging.h"

#include <wlr_all.h>

#include <QPointer>
#include <QSet>

WAYLIB_SERVER_BEGIN_NAMESPACE

namespace {
// A menu may temporarily own the keyboard without changing the text-input
// owner. Walk the popup chain because the focused popup may be nested.
bool isXdgPopupOfSurface(WSurface *popup, WSurface *parent)
{
    if (!popup || !parent || popup == parent || !parent->handle())
        return false;
    auto *surface = popup->handle();
    while (surface) {
        const auto *xdg = wlr_xdg_surface_try_from_wlr_surface(surface);
        if (!xdg || xdg->role != WLR_XDG_SURFACE_ROLE_POPUP || !xdg->popup)
            return false;
        surface = xdg->popup->parent;
        if (surface == parent->handle())
            return true;
    }
    return false;
}
}

class Q_DECL_HIDDEN WInputMethodHelperPrivate : public WObjectPrivate,
                                               public WSeatKeyboardFilter
{
    W_DECLARE_PUBLIC(WInputMethodHelper)
public:
    explicit WInputMethodHelperPrivate(WServer *s, WSeat *st, WInputMethodHelper *qq,
                                      const WInputMethodHelper::Protocols &protocols)
        : WObjectPrivate(qq)
        , server(s)
        , seat(st)
        , inputMethodManagerV2(protocols.inputMethod)
        , textInputManagerV1(protocols.textInputV1)
        , textInputManagerV2(protocols.textInputV2)
        , textInputManagerV3(protocols.textInputV3)
        , virtualKeyboardManagerV1(protocols.virtualKeyboard)
        , enabledTextInput(nullptr)
        , activeInputMethod(nullptr)
        , activeKeyboardGrab(nullptr)
    {
        Q_ASSERT(server);
        Q_ASSERT(seat);
        Q_ASSERT(inputMethodManagerV2);
        Q_ASSERT(textInputManagerV1);
        Q_ASSERT(textInputManagerV2);
        Q_ASSERT(textInputManagerV3);
        Q_ASSERT(virtualKeyboardManagerV1);
    }

    bool isInputMethodVirtualKeyboard(WInputDevice *device) const
    {
        auto *vk = device ? wlr_input_device_get_virtual_keyboard(device->handle()) : nullptr;
        return vk && activeKeyboardGrab && vk->resource && activeKeyboardGrab->resource
            && wl_resource_get_client(vk->resource)
                == wl_resource_get_client(activeKeyboardGrab->resource);
    }

    void setKeyboard(WInputDevice *device)
    {
        if (!activeKeyboardGrab || isInputMethodVirtualKeyboard(device))
            return;
        wlr_input_method_keyboard_grab_v2_set_keyboard(activeKeyboardGrab,
            device ? wlr_keyboard_from_input_device(device->handle()) : nullptr);
    }

    void resetKeyboardRouting()
    {
        forwardedKeys.clear();
        if (!seat || !seat->isValid())
            return;
        auto *device = seat->keyboardGroupKeyboard();
        if (!device)
            device = seat->keyboard();
        if (device) {
            auto *keyboard = wlr_keyboard_from_input_device(device->handle());
            wlr_seat_keyboard_send_modifiers(seat->handle(), &keyboard->modifiers);
        }
    }

    bool canFilter(WSeat *eventSeat, WInputDevice *device) const
    {
        // The input-method endpoint must never replace a native popup or
        // drag grab. The IM's virtual keyboard delivers results to the app.
        return !suspended && seat == eventSeat && activeKeyboardGrab && inputMethodActive && enabledTextInput
            && seat->keyboardFocusSurface() == enabledTextInput->focusedSurface()
            && !wlr_seat_keyboard_has_grab(seat->handle())
            && !isInputMethodVirtualKeyboard(device);
    }

    bool filterKey(WSeat *eventSeat, WInputDevice *device, uint32_t keycode,
                   uint32_t state, uint32_t timestamp) override
    {
        if (!canFilter(eventSeat, device))
            return false;
        if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
            // A press sent to the application must also be released there.
            if (!forwardedKeys.remove(keycode))
                return false;
        }
        setKeyboard(device);
        wlr_input_method_keyboard_grab_v2_send_key(activeKeyboardGrab, timestamp, keycode, state);
        if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
            forwardedKeys.insert(keycode);
        return true;
    }

    bool filterModifiers(WSeat *eventSeat, WInputDevice *device,
                         const wlr_keyboard_modifiers *modifiers) override
    {
        if (!canFilter(eventSeat, device))
            return false;
        // set_keyboard already sends modifiers on a keyboard switch.
        auto *keyboard = wlr_keyboard_from_input_device(device->handle());
        if (activeKeyboardGrab->keyboard == keyboard)
            wlr_input_method_keyboard_grab_v2_send_modifiers(activeKeyboardGrab,
                const_cast<wlr_keyboard_modifiers *>(modifiers));
        else
            setKeyboard(device);
        return true;
    }

    const QPointer<WServer> server;
    const QPointer<WSeat> seat;
    const QPointer<WInputMethodManagerV2> inputMethodManagerV2;
    const QPointer<WTextInputManagerV1> textInputManagerV1;
    const QPointer<WTextInputManagerV2> textInputManagerV2;
    const QPointer<WTextInputManagerV3> textInputManagerV3;
    const QPointer<WVirtualKeyboardManagerV1> virtualKeyboardManagerV1;
    WTextInput *enabledTextInput { nullptr };
    // Bumped by activateTextInput(): lets handleNewIMV2() tell whether
    // resendKeyboardFocus() already activated a text input by itself.
    int activationCount { 0 };
    WInputMethodV2 *activeInputMethod { nullptr };
    wlr_input_method_keyboard_grab_v2 *activeKeyboardGrab {nullptr};

    WScopedListener keyboardGrabDestroyListener;
    QSet<uint32_t> forwardedKeys;
    bool inputMethodActive = false;
    bool suspended = false;

    QList<WTextInput *> textInputs;
    QList<WInputDevice *> virtualKeyboards;
    QList<WInputPopupSurface *> popupSurfaces;

};

WInputMethodHelper::WInputMethodHelper(WServer *server, WSeat *seat, const Protocols &protocols)
    : QObject(server)
    , WObject(*new WInputMethodHelperPrivate(server, seat, this, protocols))
{
    W_D(WInputMethodHelper);
    d->seat->setKeyboardFilter(d);
    QObject::connect(d->seat, &WSeat::keyboardFocusSurfaceChanged, this, &WInputMethodHelper::resendKeyboardFocus);
    QObject::connect(d->seat, &WSeat::keyboardChanged, this, [d] {
        d->setKeyboard(d->seat->keyboard());
    });
    connect(d->inputMethodManagerV2, &WInputMethodManagerV2::newInputMethod, this, &WInputMethodHelper::handleNewIMV2);
    connect(d->textInputManagerV3, &WTextInputManagerV3::newTextInput, this, &WInputMethodHelper::handleNewTI);
    connect(d->virtualKeyboardManagerV1, &WVirtualKeyboardManagerV1::newVirtualKeyboard, this, &WInputMethodHelper::handleNewVKV1);
    connect(d->textInputManagerV1, &WTextInputManagerV1::newTextInput, this, &WInputMethodHelper::handleNewTI);
    connect(d->textInputManagerV2, &WTextInputManagerV2::newTextInput, this, &WInputMethodHelper::handleNewTI);
}

WInputMethodHelper::~WInputMethodHelper()
{
    teardown();
    W_D(WInputMethodHelper);
    d->keyboardGrabDestroyListener.disconnect();
    d->activeKeyboardGrab = nullptr;
    if (d->seat && d->seat->keyboardFilter() == d)
        d->seat->setKeyboardFilter(nullptr);
    // The wrappers tracked below have no QObject parent and their destroy
    // callbacks capture this private; the native objects may outlive the
    // helper (which is deleted before the WServer), so release them here
    // while the helper is still alive to prevent callbacks from running
    // against freed state.

    // Active input method wrapper: normally destroyed from the native
    // destroy callback; detach that callback and release it explicitly.
    if (d->activeInputMethod)
        d->activeInputMethod->removeListeners(this);
    if (d->activeInputMethod) {
        delete d->activeInputMethod;
        d->activeInputMethod = nullptr;
    }

    // Input popup surface wrappers.
    const auto popupSurfaces = d->popupSurfaces;
    d->popupSurfaces.clear();
    for (auto *popup : popupSurfaces) {
        popup->removeListeners(this);
        Q_EMIT inputPopupSurfaceV2Removed(popup);
        delete popup;
    }

    // Virtual keyboard device wrappers (also detach them from the seat).
    const auto virtualKeyboards = d->virtualKeyboards;
    d->virtualKeyboards.clear();
    for (auto *keyboard : virtualKeyboards) {
        keyboard->removeListeners(this);
        if (d->seat) {
            if (d->seat->keyboard() == keyboard && d->seat->keyboardGroupKeyboard())
                d->seat->setKeyboard(d->seat->keyboardGroupKeyboard());
            d->seat->detachInputDevice(keyboard);
        }
        delete keyboard;
    }

    if (d->seat) {
        d->seat->removeListeners(this);
        d->seat->disconnect(this);
    }
    if (d->inputMethodManagerV2) d->inputMethodManagerV2->disconnect(this);
    if (d->textInputManagerV1) d->textInputManagerV1->disconnect(this);
    if (d->textInputManagerV2) d->textInputManagerV2->disconnect(this);
    if (d->textInputManagerV3) d->textInputManagerV3->disconnect(this);
    if (d->virtualKeyboardManagerV1) d->virtualKeyboardManagerV1->disconnect(this);
}

WTextInput *WInputMethodHelper::enabledTextInput() const
{
    W_DC(WInputMethodHelper);
    return d->enabledTextInput;
}

void WInputMethodHelper::setEnabledTextInput(WTextInput *ti)
{
    W_D(WInputMethodHelper);
    if (d->enabledTextInput == ti)
        return;
    d->enabledTextInput = ti;
    updateAllPopupSurfaces();
    if (ti && ti->focusedSurface() && ti->features().testFlag(IME::F_CursorRect))
        Q_EMIT textInputCursorRectChanged(ti->cursorRect());
}

WInputMethodV2 *WInputMethodHelper::inputMethod() const
{
    W_DC(WInputMethodHelper);
    return d->activeInputMethod;
}

WSurface *WInputMethodHelper::textInputFocusSurface() const
{
    auto ti = enabledTextInput();
    return ti ? ti->focusedSurface() : nullptr;
}

QRect WInputMethodHelper::textInputCursorRect() const
{
    auto ti = enabledTextInput();
    return ti ? ti->cursorRect() : QRect();
}

void WInputMethodHelper::setInputMethod(WInputMethodV2 *im)
{
    W_D(WInputMethodHelper);
    if (d->activeInputMethod == im)
        return;
    if (d->activeInputMethod)
        d->activeInputMethod->removeListeners(this);
    d->activeInputMethod = im;
    d->inputMethodActive = false;
    if (d->activeInputMethod)
        d->activeInputMethod->listeners(this)->add(&im->handle()->events.destroy, this,
            &WInputMethodHelper::handleActiveIMDestroyed);
}

bool WInputMethodHelper::inputMethodConnected() const
{
    return inputMethod() != nullptr;
}

bool WInputMethodHelper::inputMethodActive() const
{
    return d_func()->inputMethodActive;
}

bool WInputMethodHelper::isSuspended() const
{
    return d_func()->suspended;
}

void WInputMethodHelper::deactivate()
{
    W_D(WInputMethodHelper);
    if (d->suspended)
        return;
    d->suspended = true;
    notifyLeave();
}

void WInputMethodHelper::activate()
{
    W_D(WInputMethodHelper);
    if (!d->suspended)
        return;
    d->suspended = false;
    resendKeyboardFocus();
}

void WInputMethodHelper::handleNewIMV2(wlr_input_method_v2 *imv2)
{
    W_D(WInputMethodHelper);
    // Reject input methods from other seats before wrapping: the wrapper
    // attaches native listeners in its constructor, so an early return
    // afterwards would leak it (the listeners stay registered on the native
    // handle and assert on its destroy).
    auto *imSeat = WSeat::fromHandle(imv2->seat);
    if (!imSeat || d->seat != imSeat)
        return;
    if (inputMethod()) {
        qCWarning(lcWlInputMethod) << "Ignore second creation of input on the same seat.";
        // sendUnavailable() destroys the native input method synchronously
        // (asserting its listener lists are empty afterwards); call it
        // before creating the wrapper so nothing is left attached.
        wlr_input_method_v2_send_unavailable(imv2);
        return;
    }
    auto wimv2 = new WInputMethodV2(imv2);
    setInputMethod(wimv2);
    connect(wimv2, &WInputMethodV2::committed, this, &WInputMethodHelper::handleIMCommitted);
    connect(wimv2, &WInputMethodV2::newKeyboardGrab, this, &WInputMethodHelper::handleNewKGV2);
    connect(wimv2, &WInputMethodV2::newPopupSurface, this, &WInputMethodHelper::handleNewIPSV2);
    // Once input method is online, try to resend enter to textInput
    const int activationsBeforeResend = d->activationCount;
    resendKeyboardFocus();

    // A text input enabled while no input method was online (the first window
    // at login) never gets another enable, so activate it once it holds focus.
    // After resendKeyboardFocus() a text input with a focused surface is the
    // one that owns the keyboard focus.
    // resendKeyboardFocus() can activate text inputs by itself: text input v2
    // re-emits enabled() from sendEnter(), which handleTIEnabled() already turns
    // into an activate. Only activate when the resend activated nothing: several
    // text inputs of one client can pass through handleTIEnabled() and leave the
    // same one enabled as before, so comparing enabledTextInput() is not enough.
    if (!d->suspended && d->activationCount == activationsBeforeResend) {
        if (auto *ti = enabledTextInput(); ti && ti->focusedSurface())
            activateTextInput(ti);
    }
    Q_EMIT inputMethodChanged(true);
}

void WInputMethodHelper::handleNewKGV2(wlr_input_method_keyboard_grab_v2 *kgv2)
{
    W_D(WInputMethodHelper);
    if (!d->seat || !d->seat->isValid())
        return;
    d->keyboardGrabDestroyListener.disconnect();
    d->resetKeyboardRouting();
    d->activeKeyboardGrab = kgv2;
    auto *keyboard = d->seat->keyboard();
    if (!keyboard || d->isInputMethodVirtualKeyboard(keyboard))
        keyboard = d->seat->keyboardGroupKeyboard();
    d->setKeyboard(keyboard);

    d->keyboardGrabDestroyListener.init(&kgv2->events.destroy, this, [d](void *) {
        d->activeKeyboardGrab = nullptr;
        d->keyboardGrabDestroyListener.disconnect();
        d->resetKeyboardRouting();
    });
}

void WInputMethodHelper::handleNewIPSV2(wlr_input_popup_surface_v2 *ipsv2)
{
    W_D(WInputMethodHelper);
    auto *surface = new WInputPopupSurface(ipsv2, nullptr);
    d->popupSurfaces.append(surface);
    updatePopupSurface(surface);
    Q_EMIT inputPopupSurfaceV2Added(surface);
    auto *listeners = surface->listeners(this);
    listeners->add(&ipsv2->events.destroy, this,
        [this, d, surface] (void *) {
        d->popupSurfaces.removeAll(surface);
        Q_EMIT inputPopupSurfaceV2Removed(surface);
        // Safe to destroy the wrapper from inside its own destroy
        // callback: the listener closure is reference-counted, and
        // ~WInputPopupSurface clears the reverse mapping while the
        // native popup storage is still valid.
        delete surface;
    });
}

void WInputMethodHelper::handleNewVKV1(wlr_virtual_keyboard_v1 *vkv1)
{
    W_D(WInputMethodHelper);
    if (WSeat::fromHandle(vkv1->seat) != d->seat)
        return;
    auto *keyboard = new WInputDevice(&vkv1->keyboard.base, true);
    d->virtualKeyboards.append(keyboard);
    d->seat->attachInputDevice(keyboard);
    auto *listeners = keyboard->listeners(this);
    listeners->add(&vkv1->keyboard.base.events.destroy, this,
        [this, d, keyboard] (void *) {
        if (d->seat) {
            // Switch seat keyboard to group before the virtual keyboard's
            // wlr_keyboard is destroyed. This removes handle_keyboard_destroy
            // listener from the virtual keyboard, preventing
            // wlr_seat_set_keyboard(NULL).
            if (d->seat->keyboard() == keyboard && d->seat->keyboardGroupKeyboard())
                d->seat->setKeyboard(d->seat->keyboardGroupKeyboard());
            d->seat->detachInputDevice(keyboard);
        }
        d->virtualKeyboards.removeOne(keyboard);
        // Safe to destroy the wrapper from inside its own destroy callback:
        // the listener closure is reference-counted and outlives the
        // emission, and ~WInputDevice clears the reverse mapping while the
        // native handle is still valid.
        delete keyboard;
    });
}

void WInputMethodHelper::resendKeyboardFocus()
{
    W_D(WInputMethodHelper);
    if (d->suspended || !d->seat)
        return;
    qCInfo(lcWlInputMethod()) << "resend keyboard focus";
    auto focus = d->seat->keyboardFocusSurface();
    if (isXdgPopupOfSurface(focus, textInputFocusSurface()))
        return;
    WTextInput *staleDisabledTI = nullptr;
    // Deactivate any stale enabledTextInput before re-entering surfaces (e.g.
    // when wlroots silently cleared focused_surface on surface destroy without
    // emitting disable for text-input-v3), so a sibling surface of the same
    // client neither hits activeTI == ti nor inherits the destroyed surface's
    // IME state.
    if (d->enabledTextInput
        && (!d->enabledTextInput->focusedSurface()
            || d->enabledTextInput->focusedSurface() != focus)) {
        staleDisabledTI = d->enabledTextInput;
        disableTI(staleDisabledTI);
    }
    for (auto textInput : std::as_const(d->textInputs)) {
        if (textInput->seat() != d->seat)
            continue;
        const bool leavingSurface =
            textInput->focusedSurface() && textInput->focusedSurface() != focus;
        if (leavingSurface) {
            textInput->sendLeave();
            disableTI(textInput);
        }
        const bool switchedSurface = leavingSurface || textInput == staleDisabledTI;
        if (!focus)
            continue;
        qCDebug(lcWlInputMethod()) << "trying to send focus to" << textInput << "from client" << textInput->waylandClient();
        if (focus->waylandClient() == textInput->waylandClient()) {
            qCDebug(lcWlInputMethod) << "focus sent to" << textInput;
            if (textInput->focusedSurface() != focus) {
                const int activationsBeforeEnter = d->activationCount;
                textInput->sendEnter(focus);
                // text-input-v3 does not re-emit enabled() from sendEnter():
                // when returning to a previously left text input whose client
                // kept current_enabled, re-activate it here. Skip eager
                // activation when switching directly between two surfaces of
                // the same client so non-editable sibling surfaces do not get
                // activated with stale state before the client commits.
                if (!switchedSurface
                    && d->activationCount == activationsBeforeEnter
                    && textInput->focusedSurface() == focus
                    && textInput->isEnabled()) {
                    enableTextInput(textInput);
                }
            }
        }
    }
}

void WInputMethodHelper::connectToTI(WTextInput *ti)
{
    qCDebug(lcWlInputMethod()) << "connect to text input" << ti;
    connect(ti, &WTextInput::enabled, this, &WInputMethodHelper::handleTIEnabled, Qt::UniqueConnection);
    connect(ti, &WTextInput::disabled, this, &WInputMethodHelper::handleTIDisabled, Qt::UniqueConnection);
    connect(ti, &WTextInput::committed, this, &WInputMethodHelper::handleTICommitted, Qt::UniqueConnection);
    connect(ti, &WTextInput::requestLeave, ti, &WTextInput::sendLeave, Qt::UniqueConnection);
}

void WInputMethodHelper::disableTI(WTextInput *ti)
{
    W_D(WInputMethodHelper);
    Q_ASSERT(ti);
    if (enabledTextInput() == ti) {
        // Should we consider the case when the same text input is disabled and then enabled at the same time.
        auto im = inputMethod();
        if (im && d->inputMethodActive) {
            im->sendDeactivate();
            im->sendDone();
            d->inputMethodActive = false;
        }
        if (d->activeKeyboardGrab)
            d->resetKeyboardRouting();
        setEnabledTextInput(nullptr);
    }
}

void WInputMethodHelper::handleNewTI(WTextInput *ti)
{
    W_D(WInputMethodHelper);
    qCDebug(lcWlInputMethod()) << "handle new text input" << ti
                              << "from seat:" << ti->seat();
    if (d->textInputs.contains(ti))
        return;
    d->textInputs.append(ti);
    connect(ti, &WTextInput::entityAboutToDestroy, this, [this, d, ti]{
        d->textInputs.removeAll(ti);
        disableTI(ti);
    }); // textInputs only save and traverse text inputs, do not handle connections
    // Whether this text input belongs to current seat or not, we should connect
    // its requestFocus signal for it might request focus from another seat to activate
    // itself here. For example, text input v1.
    connect(ti, &WTextInput::requestFocus, this, [this, ti, d]{
        if (!d->seat || ti->seat() != d->seat)
            return;
        connectToTI(ti);
        if (auto *surface = d->seat->keyboardFocusSurface();
            !d->suspended && surface && surface == ti->focusedSurface()) {
            ti->sendEnter(surface);
        }
    });
    if (ti->seat() && d->seat == ti->seat()) {
        connectToTI(ti);
        if (auto *surface = d->seat->keyboardFocusSurface();
            !d->suspended && surface && surface->waylandClient() == ti->waylandClient()) {
            ti->sendEnter(surface);
        }
    }
}

void WInputMethodHelper::activateTextInput(WTextInput *ti)
{
    W_D(WInputMethodHelper);
    auto im = inputMethod();
    Q_ASSERT(im);
    ++d->activationCount;
    d->inputMethodActive = true;
    im->sendActivate();
    if (ti->features().testFlag(IME::F_SurroundingText)) {
        im->sendSurroundingText(ti->surroundingText(), ti->surroundingCursor(), ti->surroundingAnchor());
    }
    im->sendTextChangeCause(ti->textChangeCause());
    if (ti->features().testFlag(IME::F_ContentType)) {
        im->sendContentType(ti->contentHints().toInt(), ti->contentPurpose());
    }
    im->sendDone();
}

void WInputMethodHelper::enableTextInput(WTextInput *ti)
{
    W_D(WInputMethodHelper);
    Q_ASSERT(ti);
    if (d->suspended || !d->seat || ti->seat() != d->seat
        || !ti->focusedSurface() || ti->focusedSurface() != d->seat->keyboardFocusSurface())
        return;
    auto im = inputMethod();
    auto activeTI = enabledTextInput();
    if (activeTI == ti)
        return;
    if (activeTI) {
        // Deactivate and clear enabledTextInput before activeTI->sendLeave():
        // v1/v2 emit disabled() from sendLeave(), so clearing first avoids
        // sending a duplicate deactivate + done to the input method.
        disableTI(activeTI);
        activeTI->sendLeave();
    }
    setEnabledTextInput(ti);
    // Try to activate input method.
    if (im)
        activateTextInput(ti);
}

void WInputMethodHelper::handleTIEnabled()
{
    WTextInput *ti = qobject_cast<WTextInput*>(sender());
    Q_ASSERT(ti);
    enableTextInput(ti);
}

void WInputMethodHelper::handleTIDisabled()
{
    WTextInput *ti = qobject_cast<WTextInput*>(sender());
    disableTI(ti);
}

void WInputMethodHelper::handleTICommitted()
{
    if (isSuspended())
        return;
    WTextInput *ti = qobject_cast<WTextInput*>(sender());
    Q_ASSERT(ti);
    if (!ti->focusedSurface()) {
        if (ti == enabledTextInput())
            qCWarning(lcWlInputMethod) << "Discard commit to unfocused but not disabled text input.";
        else
            qCDebug(lcWlInputMethod) << "Discard commit to unfocused text input" << ti;
        return;
    }
    if (ti != enabledTextInput()) {
        // When a text-input-v3 client sends enable+commit while wlroots still
        // has current_enabled == true, wlroots emits commit instead of enable.
        if (ti->isEnabled())
            enableTextInput(ti);
        return;
    }
    qCDebug(lcWlInputMethod) << "Focused text input" << ti << "committed."
                            << "Cursor rectangle:" << ti->cursorRect();
    const IME::Features features = ti->features();
    auto im = inputMethod();
    if (im) {
        if (features.testFlag(IME::F_SurroundingText)) {
            im->sendSurroundingText(ti->surroundingText(), ti->surroundingCursor(), ti->surroundingAnchor());
        }
        im->sendTextChangeCause(ti->textChangeCause());
        if (features.testFlag(IME::F_ContentType)) {
            im->sendContentType(ti->contentHints().toInt(), ti->contentPurpose());
        }
        im->sendDone();
    }
    if (features.testFlag(IME::F_CursorRect)) {
        updateAllPopupSurfaces();
        Q_EMIT textInputCursorRectChanged(ti->cursorRect());
    }
}

void WInputMethodHelper::handleIMCommitted()
{
    auto im = inputMethod();
    Q_ASSERT(im);
    auto ti = enabledTextInput();
    if (ti && ti->focusedSurface()) {
        ti->handleIMCommitted(im);
    }
}

void WInputMethodHelper::handleActiveIMDestroyed()
{
    auto im = inputMethod();
    Q_ASSERT(im);
    setInputMethod(nullptr);
    delete im;
    notifyLeave();
    Q_EMIT inputMethodChanged(false);
}

void WInputMethodHelper::notifyLeave()
{
    W_D(WInputMethodHelper);
    for (auto *ti : std::as_const(d->textInputs)) {
        if (ti->seat() == d->seat && ti->focusedSurface()) {
            ti->sendLeave();
            disableTI(ti);
        }
    }
    if (d->enabledTextInput)
        disableTI(d->enabledTextInput);
}

void WInputMethodHelper::updateAllPopupSurfaces()
{
    const auto popups = d_func()->popupSurfaces;
    for (auto *popup : popups)
        updatePopupSurface(popup);
}

void WInputMethodHelper::updatePopupSurface(WInputPopupSurface *popup)
{
    Q_ASSERT(popup->handle());
    auto *ti = enabledTextInput();
    // Only attach input popups once the enabled text input reports F_CursorRect:
    // clients like Chromium/Electron/VSCode enable text-input-v3 before sending
    // set_cursor_rectangle, so attaching earlier would show the popup at (0, 0)
    // until the first preedit triggers a cursor rectangle commit.
    WSurface *focus = (ti && ti->features().testFlag(IME::F_CursorRect))
        ? ti->focusedSurface() : nullptr;
    popup->setParentSurface(focus);
    if (focus)
        popup->sendCursorRect(ti->cursorRect());
}

WAYLIB_SERVER_END_NAMESPACE
