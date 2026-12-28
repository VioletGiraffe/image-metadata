#pragma once

#include "Jpeg.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QByteArrayView>
RESTORE_COMPILER_WARNINGS

// XMP packets: metadata as RDF/XML, where photo editors keep keywords, ratings and captions. EmbeddedMetadata::xmp reads a file's.
namespace ImageMetadata {

// Precedes the packet in a JPEG's APP1 segment
inline constexpr QByteArrayView JpegXmpHeader{ "http://ns.adobe.com/xap/1.0/\0", 29 };
// The keyword of a PNG's text chunk holding the packet
inline constexpr QByteArrayView PngXmpKeyword{ "XML:com.adobe.xmp" };

// The longest packet descriptiveXmp() reads: parsing a hostile one takes time quadratic in its size, about 10 s at this size
inline constexpr qsizetype MaxXmpSize = 1024 * 1024;
// A new packet with only those of packet's fields that stay true for a converted copy of the image: what it shows, its rating, its author
// and rights. The list is explicit: other fields describe the source file, such as its orientation, the raw settings still to be applied, or
// a video or a gain map stored after the image.
// Empty when packet has no such field, is not well-formed or is longer than MaxXmpSize.
[[nodiscard]] QByteArray descriptiveXmp(const QByteArray& packet);

// The longest packet jpegWithXmp() can write
inline constexpr qsizetype MaxJpegXmpSize = MaxJpegSegmentPayloadSize - JpegXmpHeader.size();
// jpegWithApp1() with packet. jpeg starts with SOI and holds no XMP. jpeg itself when packet is empty or longer than MaxJpegXmpSize.
[[nodiscard]] QByteArray jpegWithXmp(QByteArrayView jpeg, QByteArrayView packet);
// png with an uncompressed iTXt chunk holding packet inserted after IHDR, as the XMP specification requires. png is a whole file that holds
// no XMP. png itself when packet is empty.
[[nodiscard]] QByteArray pngWithXmp(QByteArray png, QByteArrayView packet);

} // namespace ImageMetadata
