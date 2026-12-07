// SPDX-License-Identifier: GPL-3.0-or-later

#include <random>

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QSize>
#include <gtest/gtest.h>

#include "ui/QtImageEncoder.hpp"

namespace palmier::ui {
namespace {

TEST(FramePreviewEncoder, PreservesAspectRatioAndPixels) {
    QImage source(1280, 720, QImage::Format_RGBA8888);
    const QColor color(17, 80, 192);
    source.fill(color);
    const auto encoded = QtImageEncoder::previewEncoder()(source.constBits(), 1280, 720);
    ASSERT_TRUE(encoded.isOk());

    const auto& preview = encoded.value();
    const QByteArray png = QByteArray::fromBase64(QByteArray::fromStdString(preview.pngBase64));
    const QImage image = QImage::fromData(png, "PNG");
    ASSERT_FALSE(image.isNull());
    EXPECT_EQ(image.size(), QSize(640, 360));
    EXPECT_EQ(preview.width, 640u);
    EXPECT_EQ(preview.height, 360u);
    EXPECT_EQ(image.pixelColor(639, 359), color);
}

TEST(FramePreviewEncoder, ReducesHighEntropyImagesToFitTheByteLimit) {
    QImage source(640, 640, QImage::Format_RGBA8888);
    std::mt19937 random(1);
    auto* pixel = source.bits();
    for (int n = 0; n < 640 * 640; ++n, pixel += 4) {
        const auto rgb = random();
        pixel[0] = static_cast<unsigned char>(rgb);
        pixel[1] = static_cast<unsigned char>(rgb >> 8);
        pixel[2] = static_cast<unsigned char>(rgb >> 16);
        pixel[3] = 255;
    }
    const auto encoded = QtImageEncoder::previewEncoder()(source.constBits(), 640, 640);
    ASSERT_TRUE(encoded.isOk());

    const QByteArray png =
        QByteArray::fromBase64(QByteArray::fromStdString(encoded.value().pngBase64));
    EXPECT_LE(png.size(), 512 * 1024);
    EXPECT_EQ(QImage::fromData(png, "PNG").size(), QSize(320, 320));
}

}  // namespace
}  // namespace palmier::ui
