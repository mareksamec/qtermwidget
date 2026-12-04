/*
    This file is part of QTermWidget.

    Sixel decoding ported from Konsole's Vt102Emulation (sixel support by
    Matan Ziv-Av, 2022): the default palette, the HLS hue offset, the raster
    attributes and the growing image follow that code. Restructured here as a
    standalone class with its own small state machine, so it does not depend
    on the escape sequence tokenizer and can be tested on its own.

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
*/

#ifndef SIXELDECODER_H
#define SIXELDECODER_H

#include <QImage>
#include <QList>
#include <QRgb>

namespace Konsole
{

/**
 * Decodes the data of one Sixel image into a QImage.
 *
 * A Sixel image arrives as a DCS control string: ESC P <P1>;<P2>;<P3> q <data> ST.
 * The terminal parser calls start() with the parameters before the 'q', then
 * feed() for every character of <data>, and finish() when the string ends.
 *
 * In <data>, each character from '?' to '~' paints one column of six pixels
 * (bit 0 is the top pixel) in the current color and moves one pixel right.
 * The other commands are:
 *   !<n><char>              repeat <char> n times
 *   #<i>                    select color register i
 *   #<i>;<u>;<a>;<b>;<c>    define register i (u = 1: HLS, u = 2: RGB, 0..100)
 *   "<pan>;<pad>;<w>;<h>    raster attributes: pixel aspect and image size
 *   $                       carriage return: back to the left edge
 *   -                       next line: down six pixels, back to the left edge
 *
 * Every image gets its own palette, starting from the VT340 defaults, so a
 * color defined in one image does not leak into the next.
 */
class SixelDecoder
{
public:
    /// Largest width and height of a decoded image, in pixels. Larger images
    /// are cut off; this bounds the memory one escape sequence can allocate.
    static constexpr int MaxImageDimension = 4096;
    /// Number of color registers (the size of the palette).
    static constexpr int ColorRegisters = 256;

    SixelDecoder();

    /// Begin a new image. @p backgroundSelect is the second DCS parameter (P2):
    /// 1 leaves pixels the image does not paint transparent; any other value
    /// fills them with the color of register 0, as on a VT340.
    void start(int backgroundSelect);

    /// Process one character of the image data.
    void feed(char32_t c);

    /// End the image and return it, cropped to the painted area and scaled to
    /// the requested pixel aspect ratio. Returns a null image when nothing
    /// was painted. The decoder is idle afterwards.
    QImage finish();

    /// Drop the image being decoded (the control string was cancelled).
    void abort();

    /// True between start() and finish() or abort().
    bool isActive() const { return _active; }

private:
    /// What the decoder is in the middle of reading.
    enum class State {
        Data,       ///< sixel characters and single character commands
        Repeat,     ///< the count after '!'
        Color,      ///< the parameters after '#'
        Raster      ///< the parameters after '"'
    };

    void paint(int sixel, int count);
    void finishCommand();
    void applyColorCommand();
    void applyRasterAttributes();
    bool ensureSize(int width, int height);

    bool _active = false;
    State _state = State::Data;
    QList<int> _params;         ///< parameters of the command being read

    QImage _image;              ///< ARGB32; grows as the data paints further out
    QRgb _palette[ColorRegisters];
    int _color = 0;             ///< current color register
    int _x = 0;                 ///< next column to paint
    int _band = 0;              ///< current six pixel row (band)
    int _usedWidth = 0;         ///< painted extent, used to crop in finish()
    int _usedHeight = 0;
    int _requestedWidth = 0;    ///< size from the raster attributes, if any
    int _requestedHeight = 0;
    int _aspectNumerator = 1;   ///< pixel aspect ratio (height : width)
    int _aspectDenominator = 1;
    bool _transparentBackground = false;
};

}

#endif // SIXELDECODER_H
