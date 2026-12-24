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

// A JPEG that a TIFF file embeds as a smaller copy of its first page
struct TiffJpegPreview
{
	QSize size;            // as the TIFF states it: the JPEG's own frame header is not read
	int64_t offset = 0;    // of the JPEG in the file
	int64_t length = 0;
	QByteArray jpegTables; // the JPEGTables field of the preview's IFD, when it has one: the JPEG at offset lacks these tables, see jpegWithTables()
};

struct TiffPreviews
{
	std::vector<TiffJpegPreview> jpegs; // in the order found
	// The first page's. The previews carry none of their own.
	QImageIOHandler::Transformations orientation = QImageIOHandler::TransformationNone;
};

// Returns the size bytes at offset of a file: fewer at the file's end, none past it or when the read fails
using FileRangeReader = std::function<QByteArray (int64_t offset, qsizetype size)>;

// The JPEG previews of the first page of the TIFF file that read delivers:
// - a reduced-resolution IFD stored as one JPEG-compressed strip of 8-bit YCbCr or gray, among IFD0's SubIFDs or chained right after IFD0;
// - the thumbnail of IFD0's Photoshop image resources (resource 1036).
// None unless the file is a classic TIFF: BigTIFF is not read.
// Reads the IFDs and the fields it needs, never the images.
[[nodiscard]] TiffPreviews findTiffPreviews(const FileRangeReader& read);

// jpeg with the tables of jpegTables inserted after its SOI: a whole JPEG from a strip that TIFF stores without them.
// jpeg itself when jpegTables is empty or either one lacks the SOI.
[[nodiscard]] QByteArray jpegWithTables(QByteArrayView jpegTables, QByteArray jpeg);

} // namespace ImageMetadata
