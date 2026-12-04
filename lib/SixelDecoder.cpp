/*
    This file is part of QTermWidget.

    Sixel decoding ported from Konsole's Vt102Emulation (sixel support by
    Matan Ziv-Av, 2022). See SixelDecoder.h.

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
*/

#include "SixelDecoder.h"

#include <QColor>

#include <algorithm>

using namespace Konsole;

namespace
{

/// Height of one band: every sixel character paints six pixels.
constexpr int BandHeight = 6;

/// Largest value a numeric parameter keeps; larger numbers are clamped so the
/// arithmetic on them cannot overflow.
constexpr int MaxParameter = 99999;

/// Default color registers 0..15 of a VT340, as Konsole sets them.
constexpr QRgb DefaultColors[16] = {
    qRgb(0x00, 0x00, 0x00), qRgb(0x33, 0x33, 0xCC), qRgb(0xCC, 0x23, 0x23), qRgb(0x33, 0xCC, 0x33),
    qRgb(0xCC, 0x33, 0xCC), qRgb(0x33, 0xCC, 0xCC), qRgb(0xCC, 0xCC, 0x33), qRgb(0x77, 0x77, 0x77),
    qRgb(0x44, 0x44, 0x44), qRgb(0x56, 0x56, 0x99), qRgb(0x99, 0x44, 0x44), qRgb(0x56, 0x99, 0x56),
    qRgb(0x99, 0x56, 0x99), qRgb(0x56, 0x99, 0x99), qRgb(0x99, 0x99, 0x56), qRgb(0xCC, 0xCC, 0xCC),
};

/// Convert a 0..100 percentage to a 0..255 color channel.
int percentToChannel(int percent)
{
    return std::clamp(percent, 0, 100) * 255 / 100;
}

}

SixelDecoder::SixelDecoder()
{
    std::fill(std::begin(_palette), std::end(_palette), qRgb(0, 0, 0));
}

void SixelDecoder::start(int backgroundSelect)
{
    _active = true;
    _state = State::Data;
    _params.clear();
    _image = QImage();
    std::copy(std::begin(DefaultColors), std::end(DefaultColors), _palette);
    std::fill(std::begin(_palette) + 16, std::end(_palette), qRgb(0, 0, 0));
    // Konsole starts with register 3; it is overwritten by the first '#'
    // command of practically every encoder.
    _color = 3;
    _x = 0;
    _band = 0;
    _usedWidth = 0;
    _usedHeight = 0;
    _requestedWidth = 0;
    _requestedHeight = 0;
    _aspectNumerator = 1;
    _aspectDenominator = 1;
    _transparentBackground = (backgroundSelect == 1);
}

void SixelDecoder::abort()
{
    _active = false;
    _image = QImage();
    _params.clear();
}

void SixelDecoder::feed(char32_t c)
{
    if (!_active)
        return;

    // Parameters of '!', '#' and '"': digits, separated by ';'.
    if (_state != State::Data) {
        if (c >= '0' && c <= '9') {
            if (_params.isEmpty())
                _params.append(0);
            int &value = _params.last();
            value = std::min(value * 10 + int(c - '0'), MaxParameter);
            return;
        }
        if (c == ';' && _state != State::Repeat) {
            if (_params.isEmpty())
                _params.append(0);
            _params.append(0);
            return;
        }
        // Any other character ends the command. A repeat count applies to
        // the sixel character that follows it; any other character is then
        // handled below as ordinary data.
        if (_state == State::Repeat) {
            const int count = _params.isEmpty() ? 1 : std::max(1, _params.first());
            _state = State::Data;
            _params.clear();
            if (c >= '?' && c <= '~') {
                paint(int(c - '?'), count);
                return;
            }
        } else {
            finishCommand();
        }
    }

    if (c >= '?' && c <= '~') {
        paint(int(c - '?'), 1);
        return;
    }

    switch (c) {
    case '$':
        _x = 0;
        break;
    case '-':
        _x = 0;
        ++_band;
        break;
    case '!':
        _state = State::Repeat;
        break;
    case '#':
        _state = State::Color;
        break;
    case '"':
        _state = State::Raster;
        break;
    default:
        // Line breaks and other characters between commands are ignored.
        break;
    }
    if (_state != State::Data)
        _params.clear();
}

void SixelDecoder::finishCommand()
{
    if (_state == State::Color)
        applyColorCommand();
    else if (_state == State::Raster)
        applyRasterAttributes();
    _state = State::Data;
    _params.clear();
}

void SixelDecoder::applyColorCommand()
{
    if (_params.isEmpty())
        return;
    const int index = _params.at(0);
    if (index < 0 || index >= ColorRegisters)
        return;

    if (_params.size() >= 5) {
        const int space = _params.at(1);
        if (space == 1) {
            // HLS, in that order on the wire. Like Konsole (and libsixel),
            // the hue is offset by 240 degrees: a VT340 puts blue at 0.
            const int hue = (std::clamp(_params.at(2), 0, 360) + 240) % 360;
            const int lightness = percentToChannel(_params.at(3));
            const int saturation = percentToChannel(_params.at(4));
            _palette[index] = QColor::fromHsl(hue, saturation, lightness).rgb();
        } else if (space == 2) {
            _palette[index] = qRgb(percentToChannel(_params.at(2)),
                                   percentToChannel(_params.at(3)),
                                   percentToChannel(_params.at(4)));
        } else {
            return;
        }
    }
    _color = index;
}

void SixelDecoder::applyRasterAttributes()
{
    // "Pan;Pad;Ph;Pv: pixel aspect ratio Pan:Pad (height:width) and the image
    // size. Only honoured before anything is painted, as Konsole does.
    if (_image.isNull() || (_usedWidth == 0 && _usedHeight == 0)) {
        if (_params.size() >= 2 && _params.at(0) > 0 && _params.at(1) > 0) {
            _aspectNumerator = _params.at(0);
            _aspectDenominator = _params.at(1);
        }
        if (_params.size() >= 4) {
            _requestedWidth = std::clamp(_params.at(2), 0, MaxImageDimension);
            _requestedHeight = std::clamp(_params.at(3), 0, MaxImageDimension);
            ensureSize(_requestedWidth, _requestedHeight);
        }
    }
}

bool SixelDecoder::ensureSize(int width, int height)
{
    width = std::min(width, MaxImageDimension);
    height = std::min(height, MaxImageDimension);
    if (!_image.isNull() && width <= _image.width() && height <= _image.height())
        return true;

    // Grow by at least 256 pixels in each direction so that an image painted
    // column by column is not reallocated for every column.
    const int newWidth = std::min(std::max({width, _image.width() + 256, 256}), MaxImageDimension);
    const int newHeight = std::min(std::max({height, _image.height() + 256, 256}), MaxImageDimension);
    QImage grown(newWidth, newHeight, QImage::Format_ARGB32);
    if (grown.isNull())
        return false;
    grown.fill(Qt::transparent);
    if (!_image.isNull()) {
        for (int y = 0; y < _image.height(); ++y) {
            std::copy_n(reinterpret_cast<const QRgb *>(_image.constScanLine(y)), _image.width(),
                        reinterpret_cast<QRgb *>(grown.scanLine(y)));
        }
    }
    _image = std::move(grown);
    return true;
}

void SixelDecoder::paint(int sixel, int count)
{
    const int top = _band * BandHeight;
    if (top >= MaxImageDimension || _x >= MaxImageDimension)
        return; // outside the largest image: cut off
    count = std::min(count, MaxImageDimension - _x);
    const int bottom = std::min(top + BandHeight, MaxImageDimension);

    if (!ensureSize(_x + count, bottom)) {
        abort();
        return;
    }

    if (sixel != 0) {
        const QRgb color = _palette[_color];
        for (int bit = 0; bit < BandHeight && top + bit < bottom; ++bit) {
            if (sixel & (1 << bit)) {
                QRgb *line = reinterpret_cast<QRgb *>(_image.scanLine(top + bit));
                std::fill_n(line + _x, count, color);
            }
        }
    }

    _x += count;
    _usedWidth = std::max(_usedWidth, _x);
    _usedHeight = std::max(_usedHeight, bottom);
}

QImage SixelDecoder::finish()
{
    if (!_active)
        return {};
    if (_state != State::Data)
        finishCommand();
    _active = false;

    // The raster attributes may announce a larger image than was painted;
    // that area is part of the image (usually background), so keep it.
    const int width = std::max(_usedWidth, _requestedWidth);
    int height = std::max(_usedHeight, _requestedHeight);
    // Data is painted in whole bands of six pixels, so an image whose height
    // is not a multiple of six ends with a partly used band. The announced
    // height is the real one: drop that padding.
    if (_requestedHeight > 0 && _usedHeight > _requestedHeight
        && _usedHeight - _requestedHeight < BandHeight)
        height = _requestedHeight;
    if (_image.isNull() || width <= 0 || height <= 0) {
        _image = QImage();
        return {};
    }

    QImage result = _image.copy(0, 0, std::min(width, _image.width()), std::min(height, _image.height()));
    _image = QImage();

    if (!_transparentBackground) {
        // P2 other than 1: pixels the image left alone take register 0.
        const QRgb background = _palette[0];
        for (int y = 0; y < result.height(); ++y) {
            QRgb *line = reinterpret_cast<QRgb *>(result.scanLine(y));
            for (int x = 0; x < result.width(); ++x) {
                if (qAlpha(line[x]) == 0)
                    line[x] = background;
            }
        }
    }

    if (_aspectNumerator != _aspectDenominator) {
        const int scaledHeight = std::clamp(result.height() * _aspectNumerator / _aspectDenominator,
                                            1, MaxImageDimension);
        result = result.scaled(result.width(), scaledHeight);
    }
    return result;
}
