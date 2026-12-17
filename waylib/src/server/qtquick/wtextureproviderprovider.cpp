// Copyright (C) 2024-2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "wtextureproviderprovider.h"
#include "woutputrenderwindow.h"
#include "woutputviewport.h"
#include "private/wglobal_p.h"
#include "utils/wbufferdumper.h"
#include "wsgtextureprovider.h"
#include "wayliblogging.h"

#include <QtEndian>
#include <rhi/qrhi.h>
#include <private/qsgplaintexture_p.h>
#include <memory>

WAYLIB_SERVER_BEGIN_NAMESPACE
class Q_DECL_HIDDEN WTextureCapturerPrivate : public WObjectPrivate
{
public:
    W_DECLARE_PUBLIC(WTextureCapturer)
    explicit WTextureCapturerPrivate(WTextureCapturer *qq, WTextureProviderProvider *p)
        : WObjectPrivate(qq)
        , provider(p)
        , renderWindow(p->outputRenderWindow())
    {}

    QPromise<QImage> imgPromise;
    WTextureProviderProvider *const provider;
    WOutputRenderWindow *const renderWindow;
};

static void cleanupRbResult(void *rbResult)
{
    delete static_cast<QRhiReadbackResult *>(rbResult);
}

WTextureCapturer::WTextureCapturer(WTextureProviderProvider *provider, QObject *parent)
    : QObject(parent)
    , WObject(*new WTextureCapturerPrivate(this, provider))
{

}

QFuture<QImage> WTextureCapturer::grabToImage()
{
    W_D(WTextureCapturer);
    auto future = d->imgPromise.future();

    if (d->renderWindow->inRendering()) {
        connect(d->renderWindow, &WOutputRenderWindow::renderEnd, this, &WTextureCapturer::doGrabToImage, Qt::SingleShotConnection);
    } else {
        // FIXME What if a new render process start before this job is executed?
        QMetaObject::invokeMethod(this, &WTextureCapturer::doGrabToImage, Qt::AutoConnection);
    }
    return future;
}

void WTextureCapturer::doGrabToImage()
{
    W_D(WTextureCapturer);
    disconnect(d->renderWindow,
               &WOutputRenderWindow::renderEnd,
               this,
               &WTextureCapturer::doGrabToImage);
    d->imgPromise.start();
    WSGTextureProvider *textureProvider = d->provider->wTextureProvider();
    auto *texture = textureProvider ? textureProvider->texture() : nullptr;

    // On Vulkan the provider's QRhiTexture wraps the wlroots-owned sampled
    // VkImage, which is FOREIGN-owned and may lag behind the producer fence.
    // A plain QRhi readback would sample it without the queue-family acquire
    // (undefined contents, validation failure), so read the backing
    // wlr_buffer through WBufferDumper, which runs the wlroots readback
    // acquire/release gate. If the provider holds no buffer, fail rather
    // than touching the imported image.
    QRhi *rhi = d->renderWindow->rhi();
    if (rhi && rhi->backend() == QRhi::Vulkan) {
        wlr_buffer *wlrBuffer = textureProvider ? textureProvider->wlrBuffer() : nullptr;
        if (!wlrBuffer) {
            // The primary output viewport has no cached texture provider on
            // Vulkan (its buffer is the current render target), so fall back to
            // the last committed output buffer, exactly like the capture module
            // does for output sources. WOutputViewport::lastBuffer() is backed
            // by a WPointer (null once the buffer is destroyed) and the
            // swapchain keeps the buffer alive until the next commit.
            if (auto *viewport = dynamic_cast<WOutputViewport *>(d->provider))
                wlrBuffer = viewport->lastBuffer();
        }
        if (!wlrBuffer) {
            d->imgPromise.setException(std::make_exception_ptr(
                std::runtime_error("Texture provider is not valid.")));
            d->imgPromise.finish();
            return;
        }
        QImage image;
        const auto result = WBufferDumper::dumpBufferToImage(
            wlrBuffer, d->renderWindow->renderer(), image);
        if (result == WBufferDumper::DumpResult::Success && !image.isNull()) {
            d->imgPromise.addResult(image);
        } else {
            qCWarning(lcWlTextureProvider)
                << "Vulkan texture-provider readback failed"
                << "buffer" << wlrBuffer
                << "result" << WBufferDumper::dumpResultToString(result);
            d->imgPromise.setException(std::make_exception_ptr(std::runtime_error(
                "Vulkan texture readback failed: "
                + WBufferDumper::dumpResultToString(result).toStdString())));
        }
        d->imgPromise.finish();
        return;
    }

    if (texture && texture->rhiTexture()) {
        auto *rhiTexture = texture->rhiTexture();
        qCInfo(lcWlTextureProvider) << "Perform rhi texture read back for texture" << rhiTexture;
        rhi = rhiTexture->rhi();
        QRhiCommandBuffer *cb = nullptr;
        if (!rhi || rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess) {
            d->imgPromise.setException(std::make_exception_ptr(std::runtime_error("Cannot begin texture readback.")));
            d->imgPromise.finish();
            return;
        }
        // QRhi consumes the batch on submission. Record the readback before
        // handing it over, outside any graphics or compute pass.
        auto result = std::make_unique<QRhiReadbackResult>();
        auto *updates = rhi->nextResourceUpdateBatch();
        updates->readBackTexture(QRhiReadbackDescription(rhiTexture), result.get());
        cb->resourceUpdate(updates);
        const auto frameResult = rhi->endOffscreenFrame();
        const auto size = result->pixelSize;
        const qsizetype stride = qsizetype(size.width()) * 4;
        const bool bgra = result->format == QRhiTexture::BGRA8;
        if (frameResult == QRhi::FrameOpSuccess && !size.isEmpty()
            && (bgra || result->format == QRhiTexture::RGBA8)
            && result->data.size() / stride >= size.height()) {
            // ARGB32 stores BGRA bytes on little-endian machines. Use the
            // actual readback format, which can differ from the texture's.
            const auto format = bgra && Q_BYTE_ORDER == Q_LITTLE_ENDIAN
                ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGBA8888_Premultiplied;
            QImage image(reinterpret_cast<const uchar *>(result->data.constData()),
                         size.width(), size.height(), stride, format, cleanupRbResult, result.get());
            if (!image.isNull()) {
                result.release();
                if (bgra && Q_BYTE_ORDER == Q_BIG_ENDIAN)
                    image.rgbSwap();
            }
            d->imgPromise.addResult(std::move(image));
        } else {
            d->imgPromise.setException(std::make_exception_ptr(std::runtime_error("Offscreen frame operation failed.")));
        }
    } else if (auto *plainTexture = qobject_cast<QSGPlainTexture *>(texture)) {
        // The pixman renderer selects Qt Quick's Software backend, which has
        // no QRhiTexture but stores the current pixels in QSGPlainTexture.
        const QImage image = plainTexture->image();
        if (image.isNull())
            d->imgPromise.setException(std::make_exception_ptr(std::runtime_error("Texture image is not valid.")));
        else
            d->imgPromise.addResult(image.copy());
    } else {
        d->imgPromise.setException(std::make_exception_ptr(std::runtime_error("Texture provider is not valid.")));
    }
    d->imgPromise.finish();
}

WAYLIB_SERVER_END_NAMESPACE
