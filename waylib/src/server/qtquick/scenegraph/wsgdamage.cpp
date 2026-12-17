// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "wsgdamageframe_p.h"
#include "wsgbatchrenderer_p.h"
#include "wayliblogging.h"
#include "wrenderbuffernode_p.h"

#include <QFile>
#ifdef QT_DEBUG
#include <QDir>
#include <QSaveFile>
#include <QTextStream>
#endif
#include <QSGFlatColorMaterial>
#include <QSGImageNode>
#include <QSGRectangleNode>
#include <QSGSimpleRectNode>
#include <QSGSimpleTextureNode>
#include <QSGTextureMaterial>
#include <QSGVertexColorMaterial>
#include <private/qsgadaptationlayer_p.h>
#include <private/qsgdefaultinternalimagenode_p.h>
#include <private/qsgdefaultinternalrectanglenode_p.h>

#include <atomic>
#include <cstring>

QT_BEGIN_NAMESPACE
namespace WSGBatchRenderer {

QMatrix4x4 qsg_matrixForRoot(Node *node);

#ifdef QT_DEBUG
bool failDamageStage(const char *stage)
{
    static const auto spec = qgetenv("WAYLIB_DAMAGE_FAIL").split(':');
    if (damageMode() == DamageMode::Off || spec.first() != stage)
        return false;
    static std::atomic<int> remaining = qMax(1, spec.value(1).toInt());
    if (--remaining != 0)
        return false;
    qCWarning(lcWlBufferRenderer) << "Injecting damage failure" << stage;
    return true;
}

static const QString &overlayDirectory()
{
    static const auto path = qEnvironmentVariable("WAYLIB_DAMAGE_OVERLAY_DIR");
    return path;
}

bool DamageFrame::overlayEnabled()
{
    return !overlayDirectory().isEmpty();
}

// A transparent, buffer-local overlay for a separate viewer. Never draw the
// diagnostics into a swapchain image or feed them back into the scene graph.
void DamageFrame::writeOverlay() const
{
    const QString name = QFileInfo(target.output).fileName() + QStringLiteral(".svg");
    QSaveFile file(QDir(overlayDirectory()).filePath(name));
    if (!file.open(QIODevice::WriteOnly))
        return;
    QTextStream out(&file);
    out << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << map.size.width()
        << "\" height=\"" << map.size.height() << "\">\n";
    out << "<title>Target " << target.history.version() << " buffer " << bufferVersion << "</title>\n";
    const auto layer = [&out](const char *id, const char *color, const QRegion &region) {
        out << "<g id=\"" << id << "\" fill=\"" << color << "\" fill-opacity=\"0.28\">\n";
        for (const QRect &r : region)
            out << "<rect x=\"" << r.x() << "\" y=\"" << r.y() << "\" width=\""
                << r.width() << "\" height=\"" << r.height() << "\"/>\n";
        out << "</g>\n";
    };
    layer("writes", "#35adff", writes);
    layer("repair", "#ff9933", repair - scene);
    layer("scene", "#36ed73", scene);
    layer("backdrop", "#f145c4", reads);
    out << "</svg>\n";
    out.flush();
    if (out.status() == QTextStream::Ok)
        file.commit();
}
#endif

QRect DamageFrame::project(const QRectF &bounds) const
{
    if (bounds.isEmpty())
        return {};
    if (!matrix.isAffine() || matrix(0, 2) || matrix(1, 2))
        return QRect(QPoint(), map.size);
    const QRectF projected = map.sourceToTarget().mapRect(matrix.mapRect(bounds));
    // Qt's smooth rect/image shaders offset edge vertices in device space.
    // Account for AA and single-precision transforms after mapping, not in DIPs.
    return map.pixels(projected.adjusted(-2, -2, 2, 2)).intersected(map.viewport);
}

DamageTracker::DamageTracker(Renderer *renderer)
    : r(renderer)
{
    static std::atomic<quint64> nextId = 0;
    id = ++nextId;
    if (auto *root = r->m_nodes.value(r->rootNode()))
        dirty.insert(root);
}

void DamageTracker::Delta::add(const Coverage &c)
{
    if (c.unknown || rects.size() >= DamageHistory::MaxRects)
        full = true;
    else if (!full && !c.bounds.isEmpty())
        rects.append(c.bounds);
}

void DamageTracker::changed(Node *node, QSGNode::DirtyState state)
{
    const auto *update = ImageUpdate::current;
    if (update && update->node == node->sgNode && state == QSGNode::DirtyMaterial
        && node->type() == QSGNode::GeometryNodeType && !dirty.contains(node)) {
        const auto *e = node->element();
        if (records.contains(e) && !records.value(e).unknown && e->node->matrix()) {
            const auto m = e->root ? qsg_matrixForRoot(e->root) * *e->node->matrix()
                                   : *e->node->matrix();
            if (m.isAffine()) {
                for (const auto &rect : update->local)
                    pending.add({ m.mapRect(rect) });
                return;
            }
        }
    }
    dirty.insert(node);
}

void DamageTracker::removed(Node *node)
{
    dirty.remove(node);
    if (node->type() != QSGNode::GeometryNodeType)
        return;
    const auto *e = node->element();
    const auto old = records.take(e);
    unknown -= old.unknown;
    dynamic.remove(e);
    opaqueRects.remove(e);
    pending.add(old);
}

static bool isFilledStrip(const QSGGeometry *g)
{
    if (g->drawingMode() != QSGGeometry::DrawTriangleStrip
        || g->vertexCount() != 4 || g->indexCount() || g->attributeCount() != 1
        || g->attributes() != QSGGeometry::defaultAttributes_Point2D().attributes
        || g->sizeOfVertex() != sizeof(QSGGeometry::Point2D))
        return false;
    // Even a QSGSimpleRectNode exposes writable geometry. Verify the two
    // triangles from QSGGeometry::updateRectGeometry, not just their bounds.
    const auto *v = g->vertexDataAsPoint2D();
    return v[0].x == v[1].x && v[2].x == v[3].x
        && v[0].y == v[2].y && v[1].y == v[3].y;
}

DamageTracker::Coverage DamageTracker::coverage(const Element *e)
{
    const auto *node = e->node;
    const auto *g = node->geometry();
    if (!g || !g->vertexCount())
        return {};

    // Only known Qt vertex shaders are bounded by these vertices. In
    // particular, neither !Blending nor the presence of XY implies coverage.
    const auto *shader = node->activeMaterial();
    if (!shader || (g->drawingMode() != QSGGeometry::DrawTriangles
                    && g->drawingMode() != QSGGeometry::DrawTriangleStrip
                    && g->drawingMode() != QSGGeometry::DrawTriangleFan))
        return { .unknown = true };
    const auto *image = dynamic_cast<const QSGImageNode *>(node);
    const auto *material = dynamic_cast<const QSGOpaqueTextureMaterial *>(shader);
    const bool plainTexture = typeid(*shader) == typeid(QSGOpaqueTextureMaterial)
        || typeid(*shader) == typeid(QSGTextureMaterial);
    const bool knownImage = (plainTexture || typeid(*shader) == typeid(QSGSmoothTextureMaterial))
        && (image || dynamic_cast<const QSGInternalImageNode *>(node)
            || dynamic_cast<const QSGSimpleTextureNode *>(node)
            || dynamic_cast<const QSGPainterNode *>(node));
    const bool knownRect = (typeid(*shader) == typeid(QSGFlatColorMaterial)
                            || typeid(*shader) == typeid(QSGVertexColorMaterial)
                            || typeid(*shader) == typeid(QSGSmoothColorMaterial))
        && (dynamic_cast<const QSGInternalRectangleNode *>(node)
            || dynamic_cast<const QSGRectangleNode *>(node)
            || dynamic_cast<const QSGSimpleRectNode *>(node));
    if (!knownImage && !knownRect && !dynamic_cast<const QSGGlyphNode *>(node)) {
        qCDebug(lcWlBufferRenderer) << "Unbounded scene geometry" << typeid(*node).name();
        return { .unknown = true };
    }

    if (!node->matrix() || !g->attributeCount() || g->attributes()[0].position != 0
        || g->attributes()[0].tupleSize < 2 || g->attributes()[0].type != QSGGeometry::FloatType
        || g->sizeOfVertex() < int(2 * sizeof(float)))
        return { .unknown = true };
    const auto m = e->root ? qsg_matrixForRoot(e->root) * *node->matrix() : *node->matrix();
    if (!m.isAffine())
        return { .unknown = true };

    const auto *v = static_cast<const char *>(g->vertexData());
    float x0 = FLT_MAX, x1 = -FLT_MAX, y0 = FLT_MAX, y1 = -FLT_MAX;
    for (int i = 0; i < g->vertexCount(); ++i, v += g->sizeOfVertex()) {
        float p[2];
        std::memcpy(p, v, sizeof(p));
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]))
            return { .unknown = true };
        x0 = qMin(x0, p[0]);
        x1 = qMax(x1, p[0]);
        y0 = qMin(y0, p[1]);
        y1 = qMax(y1, p[1]);
    }
    // A collapsed image quad using Qt's plain texture shaders cannot
    // rasterize a triangle. Do not apply this to smooth images (shader
    // displacement), non-finite vertices, or unknown materials.
    if ((x0 == x1 || y0 == y1) && plainTexture && dynamic_cast<const QSGInternalImageNode *>(node))
        return {};
    const auto rect = m.mapRect(QRectF(QPointF(x0, y0), QPointF(x1, y1)));
    if (!PixelMap::finite(rect) || rect.isEmpty())
        return { .unknown = true };
    auto *texture = image ? image->texture() : (material ? material->texture() : nullptr);
    // A conservative bounding box is not an occluder. Only trust a filled
    // Qt quad with a known non-blending shader, no clip, and no rotation.
    const auto *flat = dynamic_cast<const QSGFlatColorMaterial *>(node->activeMaterial());
    const bool opaque = flat && flat->color().alpha() == 255
        && !flat->flags().testFlag(QSGMaterial::Blending)
        && node->inheritedOpacity() == 1 && !node->clipList()
        && !m(0, 1) && !m(1, 0) && !m(0, 2) && !m(1, 2)
        && !m(2, 0) && !m(2, 1) && !m(2, 3)
        && typeid(*node) == typeid(QSGSimpleRectNode) && isFilledStrip(g);
    return { rect, false, dynamic_cast<QSGDynamicTexture *>(texture) != nullptr, opaque };
}

void DamageTracker::visit(Node *node)
{
    if (node->type() == QSGNode::GeometryNodeType) {
        const auto *e = node->element();
        const Coverage old = records.value(e);
        const Coverage next = coverage(e);
        pending.add(old);
        pending.add(next);
        unknown += int(next.unknown) - int(old.unknown);
        if (next.dynamic)
            dynamic.insert(e);
        else
            dynamic.remove(e);
        if (next.opaqueRect)
            opaqueRects.insert(e);
        else
            opaqueRects.remove(e);
        records.insert(e, next);
    }
    for (auto *child = node->firstChild(); child; child = child->sibling())
        visit(child);
}

void DamageTracker::settle(DamageFrame &frame, bool backdropSupported)
{
    // The updater may have cleared dirtyState or skipped the children of
    // a batch root. Visit each marked branch once with the final matrices.
    for (auto *node : std::as_const(dirty)) {
        auto *ancestor = node->parent();
        while (ancestor && !dirty.contains(ancestor))
            ancestor = ancestor->parent();
        if (!ancestor)
            visit(node);
    }
    dirty.clear();
    for (const auto *e : std::as_const(dynamic))
        pending.add(records.value(e));

    bool external = r->m_visualizer->mode() != Visualizer::VisualizeNothing
        || r->m_renderMode == QSGRendererInterface::RenderMode3D;
    QRegion effects;
    for (auto *e : std::as_const(r->m_renderNodeElements)) {
        if (dynamic_cast<SurfaceMarker *>(e->renderNode))
            continue;
        const auto *blitter = dynamic_cast<WAYLIB_SERVER_NAMESPACE::WRenderBufferNode *>(e->renderNode);
        if (!blitter || !blitter->boundedContent() || !backdropSupported
            || r->m_renderNodeElements.size() > 32) {
            external = true;
            break;
        }

        // Every bounded inline pass runs once, in painter order. Its Qt layers
        // may change without notifying the outer renderer. Rebuild every
        // effect's entire output and input, including overlaps, before any
        // pass runs. Never sample the previous frame's composited foreground.
        const auto m = frame.matrix * r->renderNodeMatrix(e);
        if (!m.isAffine() || m(0, 1) || m(1, 0) || m(0, 0) <= 0 || m(1, 1) <= 0) {
            external = true; // rotated copies may read the whole canvas
            break;
        }
        const auto sample = frame.map.sourceToTarget().mapRect(m.mapRect(blitter->rect()));
        if (!PixelMap::finite(sample)) {
            external = true;
            break;
        }
        frame.hasEffects = true;
        effects += frame.map.pixels(sample.adjusted(-2, -2, 2, 2));
        frame.reads += BackdropMap::from(sample, frame.map.size).copy;
    }
    pending.full |= external || hasExternal || unknown || !version;
    hasExternal = external;
    if (pending.full || !pending.rects.isEmpty()) {
        if (deltas.size() == DamageHistory::MaxEntries)
            deltas.removeFirst();
        deltas.append(std::exchange(pending, {}));
        ++version;
    }

    auto &target = frame.target;
    const QRect full(QPoint(), frame.map.size);
    const bool reset = target.source != id || target.map != frame.map
        || target.matrix != frame.matrix || target.resourceDpr != r->devicePixelRatio()
        || target.color != r->clearColor();
    if (reset) {
        target.history.reset(frame.map.size);
        target.cost = {};
        target.source = id;
        target.matrix = frame.matrix;
        target.map = frame.map;
        target.resourceDpr = r->devicePixelRatio();
        target.color = r->clearColor();
        target.previousReference.clear();
        target.committedReference.clear();
    }
    if (reset || version - target.cursor > quint64(deltas.size())) {
        frame.scene = full;
    } else {
        for (quint64 v = target.cursor; v < version; ++v) {
            const Delta &d = deltas.at(deltas.size() - (version - v));
            if (d.full) {
                frame.scene = full;
                break;
            }
            for (const auto &rect : d.rects) {
                frame.scene += frame.project(rect);
                if (frame.scene.rectCount() > DamageHistory::MaxRects)
                    frame.scene = frame.scene.boundingRect();
            }
        }
    }
    if (!reset)
        frame.scene += target.previousEffects;
    frame.scene += effects;
    frame.scene += std::exchange(target.backendDamage, {}) & full;
    target.previousEffects = effects;
    target.cursor = version;
    target.history.publish(frame.scene);
    frame.pending = target.history.pending();
    frame.repair = target.history.since(frame.bufferVersion);
    frame.writes = frame.repair + frame.reads;
}

void DamageTracker::collectCovers(DamageFrame &frame) const
{
    const auto &m = frame.matrix;
    if (!m.isAffine() || m(0, 1) || m(1, 0) || m(0, 2) || m(1, 2)
        || m(2, 0) || m(2, 1) || m(2, 3) || opaqueRects.size() > 32)
        return;
    for (auto *e : opaqueRects) {
        if (!e->batch || e->order <= 0)
            continue;
        const QRectF projected = frame.map.sourceToTarget().mapRect(m.mapRect(records.value(e).bounds));
        // Leave the rasterization boundary to normal drawing, including
        // pixels affected by single-precision projection.
        const auto inner = frame.map.pixels(projected.adjusted(1, 1, -1, -1), true)
            .intersected(frame.map.viewport);
        if (!inner.isEmpty() && frame.writes.intersects(inner))
            frame.covers.append({inner, e->order});
    }
}

QRect DamageTracker::bounds(const Element *e, const DamageFrame &frame) const
{
    auto it = records.constFind(e);
    if (it == records.cend() || it->unknown)
        return {QPoint(), frame.map.size};
    return frame.project(it->bounds);
}

void DamageTracker::resetResources()
{
    pipeline.reset();
    bindings.reset();
    uniform.reset();
    vertices.reset();
}

static QShader loadShader(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QShader::fromSerialized(file.readAll()) : QShader();
}

bool DamageTracker::prepareClear(const QSGRenderTarget &target)
{
    auto *rhi = r->m_rhi;
    const auto key = target.rpDesc->serializedFormat();
    const bool build = !pipeline || format != key;
    static constexpr float triangle[] = {-1, -1, 3, -1, -1, 3};
    if (build) {
        resetResources();
        const auto vs = loadShader(QStringLiteral(":/waylib/replace.vert.qsb"));
        const auto fs = loadShader(QStringLiteral(":/waylib/replace.frag.qsb"));
        if (!vs.isValid() || !fs.isValid())
            return false;
        vertices.reset(rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(triangle)));
        uniform.reset(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, 16));
        if (!vertices->create() || !uniform->create())
            return false;
        bindings.reset(rhi->newShaderResourceBindings());
        bindings->setBindings({QRhiShaderResourceBinding::uniformBuffer(
            0, QRhiShaderResourceBinding::FragmentStage, uniform.get())});
        if (!bindings->create())
            return false;
        QRhiVertexInputLayout layout;
        layout.setBindings({QRhiVertexInputBinding(2 * sizeof(float))});
        layout.setAttributes({QRhiVertexInputAttribute(0, 0, QRhiVertexInputAttribute::Float2, 0)});
        pipeline.reset(rhi->newGraphicsPipeline());
        pipeline->setFlags(QRhiGraphicsPipeline::UsesScissor);
        pipeline->setShaderStages({{QRhiShaderStage::Vertex, vs}, {QRhiShaderStage::Fragment, fs}});
        pipeline->setVertexInputLayout(layout);
        pipeline->setShaderResourceBindings(bindings.get());
        pipeline->setRenderPassDescriptor(target.rpDesc);
        if (!pipeline->create()) {
            pipeline.reset();
            return false;
        }
        format = key;
    }
    const QColor c = r->clearColor();
    const float rgba[] = {c.redF(), c.greenF(), c.blueF(), c.alphaF()};
    auto *updates = rhi->nextResourceUpdateBatch();
    if (build)
        updates->uploadStaticBuffer(vertices.get(), triangle);
    updates->updateDynamicBuffer(uniform.get(), 0, sizeof(rgba), rgba);
    target.cb->resourceUpdate(updates);
    return true;
}

void DamageTracker::replace(const DamageFrame &frame)
{
    auto *cb = frame.active.cb;
    cb->setGraphicsPipeline(pipeline.get());
    cb->setViewport({0, 0, float(frame.map.size.width()), float(frame.map.size.height())});
    cb->setShaderResources(bindings.get());
    const QRhiCommandBuffer::VertexInput input(vertices.get(), 0);
    cb->setVertexInput(0, 1, &input);
    for (const QRect &rect : frame.writes) {
        const auto s = frame.map.scissor(rect);
        cb->setScissor({s.x(), s.y(), s.width(), s.height()});
        cb->draw(3);
    }
}

std::shared_ptr<QRhiReadbackResult> DamageTracker::readback(QRhiTexture *texture)
{
    // Do not call finish() here. The compositor has not yet flushed the
    // producer waits. The window waits for verification after submission.
    // A discarded output or failed submit must not free Qt's result pointer.
    auto result = std::make_shared<QRhiReadbackResult>();
    auto *rhi = r->m_rhi;
    rhi->addCleanupCallback(result.get(), [result](QRhi *) {});
    result->completed = [rhi, key = result.get()] { rhi->removeCleanupCallback(key); };
    auto *updates = r->m_rhi->nextResourceUpdateBatch();
    updates->readBackTexture(QRhiReadbackDescription(texture), result.get());
    r->renderTarget().cb->resourceUpdate(updates);
    return result;
}

static QRhiTexture *colorTexture(const QSGRenderTarget &target)
{
    auto *rt = static_cast<QRhiTextureRenderTarget *>(target.rt);
    return rt->description().colorAttachmentAt(0)->texture();
}

bool DamageTracker::verify(DamageFrame &frame, const QSGRenderTarget &clear)
{
    const auto size = frame.map.size;
    auto *texture = colorTexture(clear);
    frame.actual = readback(texture);
    std::unique_ptr<QRhiTexture> reference(r->m_rhi->newTexture(
        texture->format(), size, 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    if (!reference->create())
        return false;
    auto *base = static_cast<QRhiTextureRenderTarget *>(clear.rt);
    const QRhiTextureRenderTargetDescription desc(QRhiColorAttachment(reference.get()),
                                                  base->description().depthStencilBuffer());
    std::unique_ptr<QRhiTextureRenderTarget> rt(r->m_rhi->newTextureRenderTarget(desc));
    rt->setRenderPassDescriptor(clear.rpDesc);
    if (!rt->create())
        return false;

    // Replay the already prepared, immutable batches. No preprocess, material
    // updates, external nodes, pass callbacks or presentation notifications.
    frame.reference = true;
    r->setRenderTarget({rt.get(), clear.rpDesc, clear.cb});
    r->m_pstate.viewportSet = r->m_pstate.scissorSet = false;
    auto &ctx = r->m_mainRenderPassContext;
    ctx.valid = true;
    clear.cb->beginPass(rt.get(), r->clearColor(), r->m_pstate.dsClear);
    r->recordRenderPass(&ctx);
    clear.cb->endPass();
    r->setRenderTarget(frame.active);
    frame.reference = false;
    frame.expected = readback(reference.get());
    rt.release()->deleteLater();
    reference.release()->deleteLater();
    return true;
}

bool DamageFrame::checkReference() const
{
    if (!expected)
        return true;
    const auto size = map.size;
    const auto &want = expected->data;
    const auto &got = actual->data;
    if (want.size() != qsizetype(size.width()) * size.height() * 4
        || got.size() != want.size() || (oldContents && oldContents->data.size() != want.size())) {
        qCCritical(lcWlBufferRenderer) << "Damage verification readback failed" << size;
        return false;
    }

    const int channels = hasAlpha ? 4 : 3;
    for (int y = 0; y < size.height(); ++y) {
        const qsizetype stride = qsizetype(size.width()) * 4;
        const auto unchanged = [&](const QByteArray &previous) {
            return previous.isEmpty() || !std::memcmp(previous.constData() + y * stride,
                                                        want.constData() + y * stride, stride);
        };
        // The common case even for a moving client is an entirely unchanged
        // scanline. Only skip it when all four comparisons are identical.
        if (unchanged(got) && unchanged(target.previousReference)
            && unchanged(target.committedReference) && (!oldContents || unchanged(oldContents->data)))
            continue;
        for (int x = 0; x < size.width(); ++x) {
            const auto offset = (qsizetype(y) * size.width() + x) * 4;
            const QPoint pixel(x, y);
            const auto differs = [&](const QByteArray &previous, const QByteArray &next) {
                return !previous.isEmpty()
                    && std::memcmp(previous.constData() + offset, next.constData() + offset, channels);
            };
            const char *error = nullptr;
            if (differs(got, want))
                error = "color";
            else if (differs(target.previousReference, want) && !scene.contains(pixel))
                error = "scene";
            else if (differs(target.committedReference, want) && !pending.contains(pixel))
                error = "commit";
            else if (oldContents && differs(oldContents->data, want) && !repair.contains(pixel))
                error = "repair";
            else if (oldContents && differs(oldContents->data, got) && !writes.contains(pixel))
                error = "outside";
            if (error) {
                qCCritical(lcWlBufferRenderer) << "damage mismatch" << error << pixel
                    << got.mid(offset, 4).toHex() << want.mid(offset, 4).toHex()
                    << target.history.version() << bufferVersion << scene
                    << pending << repair << writes << matrix;
                return false;
            }
        }
    }
    target.previousReference = want;
    qCDebug(lcWlBufferRenderer) << "Damage verified" << size << target.history.version();
    return true;
}

struct DamageTracker::Canvas
{
    QSGRenderTarget load;
    PassCost cost;
    bool readback;
    bool boundedBackdrop;
    void (*enableLoad)(QRhiTextureRenderTarget *) = nullptr;
};

void DamageTracker::render(DamageFrame &frame)
{
    auto *target = static_cast<QRhiTextureRenderTarget *>(frame.active.rt);
    switch (r->m_rhi->backend()) {
    case QRhi::OpenGLES2: {
        // The imported FBO is mirrored. Preserve is a flag on that FBO,
        // scoped to this pass (including any intervening offscreen draws).
        const auto flags = target->flags();
        renderCanvas(frame, {frame.active, GlesPassCost, true, frame.map.mirrored,
                             [](QRhiTextureRenderTarget *rt) {
                                 rt->setFlags(rt->flags() | QRhiTextureRenderTarget::PreserveColorContents);
                             }});
        if (target->flags() != flags)
            target->setFlags(flags);
        return;
    }
    case QRhi::Vulkan: {
        // LOAD requires a separately created compatible render pass. Never
        // modify its flags. A clip introduced by preprocess needs a new
        // attachment, so discard the candidate and acquire again.
        if (!target->description().depthStencilBuffer() && r->needsDepthStencil())
            return;
        const auto *texture = colorTexture(frame.active);
        renderCanvas(frame, {frame.preserve, VulkanPassCost,
                             texture && texture->flags().testFlag(QRhiTexture::UsedAsTransferSource),
                             !frame.map.mirrored});
        return;
    }
    default:
        Q_UNREACHABLE();
    }
}

void DamageTracker::renderCanvas(DamageFrame &frame, const Canvas &canvas)
{
    QElapsedTimer timer;
    timer.start();
    settle(frame, canvas.boundedBackdrop);
    const auto clear = frame.active;
    const auto *texture = colorTexture(clear);
    const bool verifyFrame = damageMode() == DamageMode::Verify && !hasExternal && !frame.hasEffects
        && texture && (texture->format() == QRhiTexture::RGBA8 || texture->format() == QRhiTexture::BGRA8)
        && canvas.readback;
    if (!verifyFrame)
        frame.target.previousReference.clear();
    const bool canPreserve = !hasExternal && !unknown && damageMode() != DamageMode::Commit
        && (damageMode() != DamageMode::Verify || verifyFrame)
        && clear.rt->sampleCount() == 1 && canvas.load.rt;
    // Bound the extra work for sparse scenes. A full-screen background
    // already rules out the fast-clear-only case.
    QRect geometry;
    if (canPreserve && !frame.writes.isEmpty() && records.size() <= 16) {
        for (const auto &record : std::as_const(records)) {
            geometry |= frame.project(record.bounds);
            if (geometry.size() == frame.map.size)
                break;
        }
    }
    const auto settleUsec = timer.nsecsElapsed() / 1000;
    frame.plan = planDamage(frame.writes, frame.map.size, canPreserve,
                            r->m_alphaBatches.size() + r->m_opaqueBatches.size(),
                            frame.target.cost, canvas.cost, pixelCount(frame.reads), settleUsec, geometry);
    frame.reason = hasExternal ? "render-node" : unknown ? "unbounded"
        : !canPreserve ? "disabled" : !frame.bufferVersion ? "new-buffer"
        : frame.plan == DrawPlan::NoDraw ? "unchanged" : settleUsec >= 1000 ? "budget" : "cost";
    const auto usec = timer.nsecsElapsed() / 1000;
    if (verifyFrame && frame.bufferVersion)
        frame.oldContents = readback(colorTexture(clear));
    if (frame.partial()) {
        if (!failDamageStage("clear") && prepareClear(canvas.load)) {
            if (canvas.enableLoad)
                canvas.enableLoad(static_cast<QRhiTextureRenderTarget *>(canvas.load.rt));
            frame.active = canvas.load;
            r->setRenderTarget(canvas.load);
            frame.reason = "partial";
        } else {
            frame.reason = "clear-pipeline";
            frame.plan = DrawPlan::FullClear;
            frame.writes = QRect(QPoint(), frame.map.size);
        }
    }

    frame.valid = true;
    auto &ctx = r->m_mainRenderPassContext;
    if (frame.plan != DrawPlan::NoDraw || verifyFrame) {
        r->prepareRenderPass(&ctx);
        if (!frame.valid) {
            ctx.valid = false;
            return;
        }
        if (frame.partial() && !frame.hasEffects)
            collectCovers(frame);
        if (frame.plan != DrawPlan::NoDraw) {
            r->beginRenderPass(&ctx);
            if (frame.partial())
                replace(frame);
            if (frame.partial() && failDamageStage("draw")) {
                // Simulate losing a pass after replacing the old pixels.
                ctx.valid = false;
                frame.valid = false;
            } else {
                r->recordRenderPass(&ctx);
            }
            r->endRenderPass(&ctx);
        }
        if (frame.valid && verifyFrame && !verify(frame, clear)) {
            ctx.valid = false;
            frame.valid = false;
        }
    } else if (r->m_elementsToDelete.size()) {
        for (int i = 0; i < r->m_opaqueBatches.size(); ++i)
            r->m_opaqueBatches.at(i)->cleanupRemovedElements();
        for (int i = 0; i < r->m_alphaBatches.size(); ++i)
            r->m_alphaBatches.at(i)->cleanupRemovedElements();
        r->deleteRemovedElements();
    }
    if (frame.valid)
        frame.target.cost.observe(frame.draws, frame.stencilDraws, frame.writes.rectCount(), frame.plan);
    qCDebug(lcWlBufferRenderer) << "Damage frame" << id << version
        << "target" << frame.target.history.version() << "buffer" << frame.bufferVersion
        << frame.map.size << frame.map.dpr << "scene" << pixelCount(frame.scene)
        << "commit" << pixelCount(frame.pending) << "repair" << pixelCount(frame.repair)
        << "writes" << pixelCount(frame.writes) << frame.writes.rectCount()
        << (frame.partial() ? "PartialReplace" : frame.plan == DrawPlan::NoDraw ? "NoDraw" : "FullClear")
        << frame.reason << "skipped" << frame.skipped << "occluded" << frame.occluded
        << "draws" << frame.draws << "backdrop" << pixelCount(frame.reads)
        << "plan-us" << usec << "valid" << frame.valid
        << "output" << frame.target.output << "committed" << frame.target.history.committed()
        << "rects" << frame.scene.rectCount() << frame.pending.rectCount() << frame.repair.rectCount()
        << "batches" << frame.batches << "stencil" << frame.stencilDraws;
}

} // namespace WSGBatchRenderer
QT_END_NAMESPACE
