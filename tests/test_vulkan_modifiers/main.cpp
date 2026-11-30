// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include <wbackend.h>
#include <wrenderhelper.h>
#include <wserver.h>
#include <wlr_all.h>

#include <drm_fourcc.h>
#include <vulkan/vulkan.h>

#include <QGuiApplication>
#include <QScopeGuard>
#include <QTest>
#include <QVarLengthArray>
#include <QVector>

#include <algorithm>

WAYLIB_SERVER_USE_NAMESPACE

namespace {
// Mirrors the DMA-BUF texture import query in dde-wlroots
// (render/vulkan/pixel_format.c and texture.c): external DMA-BUF memory with a
// DRM format modifier, mutable-sRGB format list when the format has an sRGB
// variant, and the same non-mutable fallback when that query is unsupported.
bool queryExtent(VkPhysicalDevice phdev, VkFormat format, VkFormat srgb,
                 uint64_t modifier, VkImageUsageFlags usage, VkExtent2D *extent)
{
    auto query = [&](VkFormat vkFormat, VkFormat vkSrgb) {
        VkFormat viewFormats[2] = { vkFormat, vkSrgb ? vkSrgb : vkFormat };
        VkImageFormatListCreateInfo listInfo = {};
        listInfo.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
        listInfo.viewFormatCount = vkSrgb ? 2u : 1u;
        listInfo.pViewFormats = viewFormats;

        VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifierInfo = {};
        modifierInfo.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT;
        modifierInfo.pNext = &listInfo;
        modifierInfo.drmFormatModifier = modifier;
        modifierInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VkPhysicalDeviceExternalImageFormatInfo externalInfo = {};
        externalInfo.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
        externalInfo.pNext = &modifierInfo;
        externalInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

        VkPhysicalDeviceImageFormatInfo2 formatInfo = {};
        formatInfo.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
        formatInfo.pNext = &externalInfo;
        formatInfo.format = vkFormat;
        formatInfo.type = VK_IMAGE_TYPE_2D;
        formatInfo.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
        formatInfo.usage = usage;
        if (vkSrgb)
            formatInfo.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

        VkExternalImageFormatProperties externalProps = {};
        externalProps.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
        VkImageFormatProperties2 properties = {};
        properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
        properties.pNext = &externalProps;
        if (vkGetPhysicalDeviceImageFormatProperties2(phdev, &formatInfo, &properties) != VK_SUCCESS)
            return false;
        if (!(externalProps.externalMemoryProperties.externalMemoryFeatures
              & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)) {
            return false;
        }
        extent->width = properties.imageFormatProperties.maxExtent.width;
        extent->height = properties.imageFormatProperties.maxExtent.height;
        return extent->width > 0 && extent->height > 0;
    };

    if (srgb) {
        if (query(format, srgb))
            return true;
    }
    return query(format, VK_FORMAT_UNDEFINED);
}

bool dominates(const VkExtent2D &a, const VkExtent2D &b)
{
    return a.width >= b.width && a.height >= b.height
        && (a.width > b.width || a.height > b.height);
}
} // namespace

class VulkanModifierTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void advertisedTextureModifiersAreNotDominated()
    {
        QVERIFY(WRenderHelper::restrictVulkanTextureFormats(nullptr));

        WServer server;
        auto *backend = server.attach<WBackend>();
        server.start();

        auto *renderer = WRenderHelper::createRenderer(backend->handle(),
                                                       QSGRendererInterface::Vulkan);
        if (!renderer)
            QSKIP("Vulkan renderer is not available");
        const auto rendererCleanup = qScopeGuard([&] { wlr_renderer_destroy(renderer); });

        auto phdev = wlr_vk_renderer_get_physical_device(renderer);
        QVERIFY(phdev);

        const wlr_drm_format_set *textureSet =
            wlr_renderer_get_texture_formats(renderer, WLR_BUFFER_CAP_DMABUF);
        QVERIFY(textureSet);

        struct Check {
            uint32_t drmFormat;
            VkFormat vkFormat;
            VkFormat vkSrgb;
            const char *name;
        };
        const Check checks[] = {
            { DRM_FORMAT_XRGB8888, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB,
              "XRGB8888" },
            { DRM_FORMAT_ARGB8888, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_UNDEFINED,
              "ARGB8888" },
            { DRM_FORMAT_XBGR8888, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB,
              "XBGR8888" },
            { DRM_FORMAT_ABGR8888, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED,
              "ABGR8888" },
        };

        // Snapshot the advertised modifiers before filtering, because
        // restrictVulkanTextureFormats() mutates the renderer's texture set.
        QVector<QVector<uint64_t>> initialModifiers;
        for (const auto &check : checks) {
            QVector<uint64_t> modifiers;
            const auto *format = wlr_drm_format_set_get(textureSet, check.drmFormat);
            if (format) {
                modifiers.reserve(format->len);
                for (size_t i = 0; i < format->len; ++i)
                    modifiers.append(format->modifiers[i]);
            }
            initialModifiers.append(modifiers);
        }

        QVERIFY(WRenderHelper::restrictVulkanTextureFormats(renderer));

        // YUV formats need a VkSamplerYcbcrConversion that the Qt wrapper
        // cannot express and must stay excluded.
        static const uint32_t ycbcrFormats[] = {
            DRM_FORMAT_UYVY, DRM_FORMAT_YUYV, DRM_FORMAT_NV12, DRM_FORMAT_NV16,
            DRM_FORMAT_YUV420, DRM_FORMAT_YUV422, DRM_FORMAT_YUV444,
#ifdef DRM_FORMAT_P010
            DRM_FORMAT_P010,
#endif
#ifdef DRM_FORMAT_P210
            DRM_FORMAT_P210,
#endif
#ifdef DRM_FORMAT_P012
            DRM_FORMAT_P012,
#endif
#ifdef DRM_FORMAT_P016
            DRM_FORMAT_P016,
#endif
#ifdef DRM_FORMAT_Q410
            DRM_FORMAT_Q410,
#endif
        };
        for (uint32_t format : ycbcrFormats)
            QVERIFY(!wlr_drm_format_set_get(textureSet, format));

        const VkImageUsageFlags usage =
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        for (int c = 0; c < int(sizeof(checks) / sizeof(checks[0])); ++c) {
            const auto &check = checks[c];
            const auto &initial = initialModifiers[c];
            QVERIFY2(!initial.isEmpty(), check.name);

            QVarLengthArray<VkExtent2D, 16> extents;
            extents.reserve(initial.size());
            for (uint64_t modifier : initial) {
                VkExtent2D extent = {};
                QVERIFY2(queryExtent(phdev, check.vkFormat, check.vkSrgb,
                                     modifier, usage, &extent),
                         qPrintable(QStringLiteral("%1 modifier 0x%2 is advertised but not importable")
                                        .arg(QString::fromLatin1(check.name))
                                        .arg(modifier, 16, 16, QLatin1Char('0'))));
                extents.append(extent);
            }

            // Expected result: remove exactly the modifiers strictly dominated
            // by another modifier of the same format in both width and height.
            QVector<uint64_t> expected;
            for (int i = 0; i < initial.size(); ++i) {
                bool dominated = false;
                for (int j = 0; j < initial.size(); ++j) {
                    if (i != j && dominates(extents[j], extents[i])) {
                        dominated = true;
                        break;
                    }
                }
                if (!dominated)
                    expected.append(initial[i]);
            }
            std::sort(expected.begin(), expected.end());
            QVERIFY2(!expected.isEmpty(), check.name);

            const auto *format = wlr_drm_format_set_get(textureSet, check.drmFormat);
            QVERIFY2(format && format->len > 0, check.name);
            QVector<uint64_t> actual;
            actual.reserve(format->len);
            for (size_t i = 0; i < format->len; ++i)
                actual.append(format->modifiers[i]);
            std::sort(actual.begin(), actual.end());
            QVERIFY2(actual == expected,
                     qPrintable(QStringLiteral("%1 actual modifiers differ from expected maximal set")
                                    .arg(QString::fromLatin1(check.name))));

            // Filtering is idempotent: a second call must not remove anything.
            QVERIFY(WRenderHelper::restrictVulkanTextureFormats(renderer));
            QVector<uint64_t> afterSecondPass;
            format = wlr_drm_format_set_get(textureSet, check.drmFormat);
            QVERIFY2(format && format->len > 0, check.name);
            afterSecondPass.reserve(format->len);
            for (size_t i = 0; i < format->len; ++i)
                afterSecondPass.append(format->modifiers[i]);
            std::sort(afterSecondPass.begin(), afterSecondPass.end());
            QCOMPARE(afterSecondPass, expected);
        }
    }
};

int main(int argc, char **argv)
{
    qputenv("WLR_BACKENDS", "headless");
    qputenv("WLR_RENDERER", "vulkan");
    WServer::initializeQPA();
    QGuiApplication app(argc, argv);
    VulkanModifierTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "main.moc"
