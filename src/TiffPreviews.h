#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QByteArrayView>
#include <QImageIOHandler>
#include <QSize>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace ImageMetadata {

// A smaller copy of its first page that a TIFF file embeds: a JPEG, or an uncompressed bitmap
struct TiffPreview
{
	QSize size;            // as the TIFF states it: a JPEG's own frame header is not read
	int64_t offset = 0;    // of the JPEG or the bitmap in the file
	int64_t length = 0;
	int bitmapSamples = 0; // a bitmap's 8-bit samples per pixel, stored without padding: 3 for RGB, 1 for gray. 0 for a JPEG.
	QByteArray jpegTables; // the JPEGTables field of the preview's IFD, when it has one: the JPEG at offset lacks these tables, see jpegWithTables()
};

struct TiffPreviews
{
	std::vector<TiffPreview> images; // in the order found
	QSize fullSize; // of the image they are smaller copies of, as stored; empty when the TIFF does not state it
	// The first page's. The previews carry none of their own.
	QImageIOHandler::Transformations orientation = QImageIOHandler::TransformationNone;
};

// The image of a TIFF file whose IFD0 holds only a smaller copy of it
struct TiffFullSizeImage
{
	uint32_t ifdOffset = 0;
	QSize size; // as stored
	QImageIOHandler::Transformations orientation = QImageIOHandler::TransformationNone; // IFD0's when the image's own IFD states none

	[[nodiscard]] QSize uprightSize() const { return orientation.testFlag(QImageIOHandler::TransformationRotate90) ? size.transposed() : size; }
};

// Returns the size bytes at offset of a file: fewer at the file's end, none past it or when the read fails
using FileRangeReader = std::function<QByteArray (int64_t offset, qsizetype size)>;
// Reads from file, which must outlive the reader
[[nodiscard]] FileRangeReader rangeReaderOf(QByteArrayView file);

// The previews of the first page of the TIFF file that read delivers:
// - a reduced-resolution IFD among IFD0's SubIFDs or chained right after IFD0, stored as one 8-bit strip: JPEG-compressed YCbCr or gray, or
//   uncompressed RGB or gray;
// - IFD0 itself, stored so, when the file starts with a preview: see findTiffImageBehindPreview(). No chained IFD then;
// - the thumbnail of IFD0's Photoshop image resources (resource 1036).
// None unless the file is a classic TIFF: BigTIFF is not read.
// Reads the IFDs and the fields it needs, never the images.
[[nodiscard]] TiffPreviews findTiffPreviews(const FileRangeReader& read);

// TIFF readers show IFD0's image, but a file may start with a thumbnail: TIFF/EP allows it, and libtiff's thumbnail tool writes it.
// Empty unless IFD0 is marked as a reduced-resolution image, and an IFD not so marked holds an image of more pixels:
// - the largest of IFD0's SubIFDs;
// - else the first chained after IFD0.
// Classic TIFF only. Reads the IFDs, never the images: the image found may be one no decoder supports, such as raw sensor data.
[[nodiscard]] std::optional<TiffFullSizeImage> findTiffImageBehindPreview(const FileRangeReader& read);

// jpeg with the tables of jpegTables inserted after its SOI: a whole JPEG from a strip that TIFF stores without them.
// jpeg itself when jpegTables is empty or either one lacks the SOI.
[[nodiscard]] QByteArray jpegWithTables(QByteArrayView jpegTables, QByteArray jpeg);

} // namespace ImageMetadata
