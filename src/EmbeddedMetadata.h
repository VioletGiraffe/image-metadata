#pragma once

#include "Exif.h"
#include "Jpeg.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QByteArrayView>
#include <QImageIOHandler>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <optional>

namespace ImageMetadata {

// TIFF's SampleFormat values
enum class SampleFormat : uint8_t { UnsignedInteger = 1, SignedInteger = 2, Float = 3 };

// The bits an image file stores each sample in
struct BitDepth
{
	enum class Unit : uint8_t
	{
		Channel,      // a pixel's color or alpha channel
		PaletteIndex, // a pixel's index into the palette
		RawSample,    // a camera raw's sample, as the sensor delivers it
		RawYCbCr,     // a camera raw's luma or chroma sample, converted from the sensor's in the camera
	};

	int bits = 0;
	Unit unit = Unit::Channel;
	std::optional<SampleFormat> format; // set where the file states it: a TIFF's or a DNG's

	bool operator==(const BitDepth&) const = default;
};

// The channels an image file stores per pixel
struct Channels
{
	enum class Model : uint8_t { Gray, Rgb, Palette, YCbCr, Cmyk, Ycck, Lab };

	int count = 0; // alpha included; 1 for a palette index
	Model model = Model::Rgb;
	bool alpha = false;        // the last channel is alpha
	bool transparency = false; // transparency without an alpha channel: a PNG's tRNS chunk, a GIF's transparent index

	bool operator==(const Channels&) const = default;
};

// The EXIF, the ICC profile, the XMP, the bit depth and the channels an image file states; a JPEG's traits
struct EmbeddedMetadata
{
	// A TIFF's describe its first page, or the full-size image when the file starts with a preview, see findTiffImageBehindPreview():
	// - without the BitsPerSample and SampleFormat that bitDepth holds;
	// - without the SamplesPerPixel, PhotometricInterpretation and ExtraSamples that channels holds;
	// - without IFD1: the IFDs after IFD0 are its other pages or reduced-resolution images, not EXIF's thumbnail.
	ExifTags exif;
	QByteArray iccProfile; // empty without one
	QByteArray xmp;        // the XMP packet, empty without one; a JPEG's without its extended part
	std::optional<BitDepth> bitDepth; // absent where the file does not state it, or where the samples differ in depth or format
	std::optional<Channels> channels; // absent where the file does not state them, or states a layout Channels does not name
	int pageCount = 0; // a TIFF's, as tiffPageCount() counts them; 0 for other formats
	std::optional<JpegTraits> jpegTraits; // a JPEG's, where its headers parse
};

// A JPEG's, a TIFF's, a PNG's, a WebP's, a GIF's or a BMP's, by content; empty for any other file
[[nodiscard]] EmbeddedMetadata readEmbeddedMetadata(QByteArrayView file);
// The orientation a PNG or a WebP states in its EXIF, which Qt's image reader ignores; none when it states none. Empty for any other file.
// file may be cut short: EXIF past its end is not found. A WebP stores it after the image.
[[nodiscard]] std::optional<QImageIOHandler::Transformations> pngOrWebPOrientation(QByteArrayView file);
// The frames an animated PNG states; 1 for any other PNG, 0 for any other file
[[nodiscard]] int pngFrameCount(QByteArrayView png);

} // namespace ImageMetadata
