#pragma once

#include "Exif.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QByteArrayView>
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

// The EXIF, the ICC profile and the bit depth an image file states
struct EmbeddedMetadata
{
	ExifTags exif; // a TIFF's without the BitsPerSample and SampleFormat that bitDepth holds
	QByteArray iccProfile; // empty without one
	std::optional<BitDepth> bitDepth; // absent where the file does not state it, or where a TIFF's samples differ in depth or format
};

// A JPEG's, a TIFF's, a PNG's or a WebP's, by content; empty for any other file
[[nodiscard]] EmbeddedMetadata readEmbeddedMetadata(QByteArrayView file);

} // namespace ImageMetadata
