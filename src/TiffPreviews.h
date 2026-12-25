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
	// The first page's. The previews carry none of their own.
	QImageIOHandler::Transformations orientation = QImageIOHandler::TransformationNone;
};

// Returns the size bytes at offset of a file: fewer at the file's end, none past it or when the read fails
using FileRangeReader = std::function<QByteArray (int64_t offset, qsizetype size)>;

// The previews of the first page of the TIFF file that read delivers:
// - a reduced-resolution IFD among IFD0's SubIFDs or chained right after IFD0, stored as one 8-bit strip: JPEG-compressed YCbCr or gray, or
//   uncompressed RGB or gray;
// - the thumbnail of IFD0's Photoshop image resources (resource 1036).
// None unless the file is a classic TIFF: BigTIFF is not read.
// Reads the IFDs and the fields it needs, never the images.
[[nodiscard]] TiffPreviews findTiffPreviews(const FileRangeReader& read);

// jpeg with the tables of jpegTables inserted after its SOI: a whole JPEG from a strip that TIFF stores without them.
// jpeg itself when jpegTables is empty or either one lacks the SOI.
[[nodiscard]] QByteArray jpegWithTables(QByteArrayView jpegTables, QByteArray jpeg);

} // namespace ImageMetadata
