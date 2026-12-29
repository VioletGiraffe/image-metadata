#include "TiffPreviews.h"
#include "TiffStructure.h"

DISABLE_COMPILER_WARNINGS
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace ImageMetadata {

namespace {

constexpr uint16_t NewSubfileTypeTag = 0x00FE, SubfileTypeTag = 0x00FF, ImageWidthTag = 0x0100, ImageLengthTag = 0x0101, BitsPerSampleTag = 0x0102,
	CompressionTag = 0x0103, PhotometricTag = 0x0106, StripOffsetsTag = 0x0111, OrientationTag = 0x0112, SamplesPerPixelTag = 0x0115,
	StripByteCountsTag = 0x0117, PlanarConfigurationTag = 0x011C, SubIfdsTag = 0x014A, JpegTablesTag = 0x015B, PhotoshopTag = 0x8649;
constexpr uint16_t ByteType = 1, ShortType = 3, LongType = 4, UndefinedType = 7, IfdType = 13;

// Limits on what a file can make a search through its IFDs read
constexpr size_t MaxSubIfds = 16;
constexpr int MaxChainedIfds = 16;
constexpr uint32_t MaxJpegTablesSize = 64 * 1024;
constexpr int MaxPhotoshopResources = 1024;

constexpr uint32_t MaxPreviewSide = 65535; // a JPEG's limit
constexpr uint32_t MaxImageSide = std::numeric_limits<int>::max();
constexpr uint32_t TransparencyMask = 4; // NewSubfileType's bit 2
constexpr QByteArrayView Soi{ "\xFF\xD8", 2 }, Eoi{ "\xFF\xD9", 2 };

struct Field
{
	uint16_t tag = 0;
	uint16_t type = 0;
	uint32_t count = 0;
	int64_t valueOffset = 0; // in the file: within the entry when the value fits the entry's 4 bytes
};

struct Ifd
{
	std::vector<Field> fields;
	int64_t next = 0; // the next IFD's offset; 0 at the end of the chain

	[[nodiscard]] const Field* field(uint16_t tag) const noexcept
	{
		const auto found = std::ranges::find(fields, tag, &Field::tag);
		return found != fields.end() ? &*found : nullptr;
	}
};

// A TIFF file read through a FileRangeReader, which must outlive it
class TiffFile
{
public:
	explicit TiffFile(const FileRangeReader& read)
		: _read{ read }
	{
		const QByteArray header = read(0, 8);
		if (const std::optional<TiffView> tiff = tiffView(header))
		{
			_littleEndian = tiff->littleEndian;
			_firstIfd = tiff->read32(4);
		}
	}

	// 0 unless the file is a classic TIFF
	[[nodiscard]] int64_t firstIfd() const noexcept { return _firstIfd; }

	// Empty unless the whole IFD at offset reads. Leaves out the fields of an unknown type.
	[[nodiscard]] std::optional<Ifd> ifdAt(int64_t offset) const
	{
		if (offset < 8)
			return std::nullopt;

		const QByteArray countBytes = _read(offset, 2);
		if (countBytes.size() < 2)
			return std::nullopt;

		// The entries, then the next IFD's offset
		const qsizetype entryCount = view(countBytes).read16(0), entriesSize = entryCount * 12;
		const QByteArray entryBytes = _read(offset + 2, entriesSize + 4);
		if (entryBytes.size() < entriesSize + 4)
			return std::nullopt;

		const TiffView entries = view(entryBytes);
		Ifd ifd{ .next = entries.read32(entriesSize) };
		for (qsizetype entry = 0; entry < entriesSize; entry += 12)
		{
			const uint16_t type = entries.read16(entry + 2);
			const uint32_t count = entries.read32(entry + 4);
			if (typeSize(type) == 0)
				continue;

			const bool valueInEntry = uint64_t{ count } * static_cast<uint64_t>(typeSize(type)) <= 4;
			ifd.fields.push_back({ .tag = entries.read16(entry), .type = type, .count = count,
				.valueOffset = valueInEntry ? offset + 2 + entry + 8 : int64_t{ entries.read32(entry + 8) } });
		}
		return ifd;
	}

	// The first maxCount values of a BYTE, SHORT, LONG or IFD field; empty for another type, or when they do not read
	[[nodiscard]] std::vector<uint32_t> values(const Field& field, size_t maxCount) const
	{
		if (field.type != ByteType && field.type != ShortType && field.type != LongType && field.type != IfdType)
			return {};

		const auto count = static_cast<qsizetype>(std::min<size_t>(field.count, maxCount));
		const qsizetype valueSize = typeSize(field.type);
		const QByteArray valueBytes = _read(field.valueOffset, count * valueSize);
		if (valueBytes.size() < count * valueSize)
			return {};

		const TiffView data = view(valueBytes);
		std::vector<uint32_t> result;
		result.reserve(static_cast<size_t>(count));
		for (qsizetype i = 0; i < count; ++i)
			result.push_back(valueSize == 1 ? static_cast<uchar>(valueBytes[i]) : valueSize == 2 ? data.read16(i * 2) : data.read32(i * 4));
		return result;
	}

	// The first value of ifd's field tag, as values() reads it; empty when ifd has no such field
	[[nodiscard]] std::optional<uint32_t> value(const Ifd& ifd, uint16_t tag) const
	{
		const Field* field = ifd.field(tag);
		const std::vector<uint32_t> first = field ? values(*field, 1) : std::vector<uint32_t>{};
		return first.empty() ? std::nullopt : std::optional{ first.front() };
	}

	[[nodiscard]] QByteArray bytes(int64_t offset, qsizetype size) const { return _read(offset, size); }

private:
	[[nodiscard]] TiffView view(QByteArrayView bytes) const noexcept { return { bytes, _littleEndian }; }

private:
	const FileRangeReader& _read;
	bool _littleEndian = true;
	int64_t _firstIfd = 0;
};

// NewSubfileType's bit 0, or the older SubfileType's value 2: a smaller copy of another image
bool isReducedResolution(const TiffFile& tiff, const Ifd& ifd)
{
	return (tiff.value(ifd, NewSubfileTypeTag).value_or(0) & 1) != 0 || tiff.value(ifd, SubfileTypeTag) == 2u;
}

// Empty when ifd does not state it
QSize storedSize(const TiffFile& tiff, const Ifd& ifd)
{
	const uint32_t width = tiff.value(ifd, ImageWidthTag).value_or(0), height = tiff.value(ifd, ImageLengthTag).value_or(0);
	return width <= MaxImageSide && height <= MaxImageSide ? QSize{ static_cast<int>(width), static_cast<int>(height) } : QSize{ 0, 0 };
}

int64_t pixelCount(QSize size)
{
	return int64_t{ size.width() } * size.height();
}

// ifd's image when it is a preview findTiffPreviews() hands out
std::optional<TiffPreview> reducedResolutionPreview(const TiffFile& tiff, const Ifd& ifd)
{
	constexpr uint32_t NoCompression = 1, JpegCompression = 7, GrayPhotometric = 1, RgbPhotometric = 2, YCbCrPhotometric = 6, ChunkyPlanes = 1;
	const auto value = [&](uint16_t tag) { return tiff.value(ifd, tag); };

	const bool jpeg = value(CompressionTag) == JpegCompression;
	if (!isReducedResolution(tiff, ifd) || (value(NewSubfileTypeTag).value_or(0) & TransparencyMask) != 0 || (!jpeg && value(CompressionTag) != NoCompression))
		return std::nullopt;

	// Not an RGB JPEG: a JPEG decoder takes three unmarked components for YCbCr
	const uint32_t samples = value(SamplesPerPixelTag).value_or(1);
	const bool gray = samples == 1 && value(PhotometricTag) == GrayPhotometric;
	const bool color = samples == 3 && value(PhotometricTag) == (jpeg ? YCbCrPhotometric : RgbPhotometric)
		&& value(PlanarConfigurationTag).value_or(ChunkyPlanes) == ChunkyPlanes;
	if (!gray && !color)
		return std::nullopt;

	const Field* bitsPerSample = ifd.field(BitsPerSampleTag);
	const std::vector<uint32_t> bits = bitsPerSample ? tiff.values(*bitsPerSample, samples) : std::vector<uint32_t>{};
	if (bits.size() != samples || std::ranges::any_of(bits, [](uint32_t sampleBits) { return sampleBits != 8; }))
		return std::nullopt;

	// One strip holds the whole image; of a JPEG-compressed one, several strips, or tiles, are one JPEG each
	const Field* stripOffsets = ifd.field(StripOffsetsTag);
	const Field* stripByteCounts = ifd.field(StripByteCountsTag);
	if (!stripOffsets || !stripByteCounts || stripOffsets->count != 1 || stripByteCounts->count != 1)
		return std::nullopt;

	const uint32_t width = value(ImageWidthTag).value_or(0), height = value(ImageLengthTag).value_or(0);
	const std::optional<uint32_t> offset = value(StripOffsetsTag), length = value(StripByteCountsTag);
	if (width == 0 || height == 0 || width > MaxPreviewSide || height > MaxPreviewSide || !offset || length.value_or(0) == 0)
		return std::nullopt;

	TiffPreview preview{ .size = { static_cast<int>(width), static_cast<int>(height) }, .offset = *offset, .length = *length };
	if (!jpeg)
	{
		preview.bitmapSamples = static_cast<int>(samples);
		preview.length = int64_t{ width } * height * samples;
		return *length >= preview.length ? std::optional{ preview } : std::nullopt;
	}

	if (const Field* jpegTables = ifd.field(JpegTablesTag))
	{
		if ((jpegTables->type != ByteType && jpegTables->type != UndefinedType) || jpegTables->count > MaxJpegTablesSize)
			return std::nullopt;

		preview.jpegTables = tiff.bytes(jpegTables->valueOffset, jpegTables->count);
		if (preview.jpegTables.size() < qsizetype{ jpegTables->count })
			return std::nullopt;
	}
	return preview;
}

// The JPEG thumbnail of the Photoshop image resources that field holds, when they have one
std::optional<TiffPreview> photoshopThumbnail(const TiffFile& tiff, const Field& field)
{
	if (field.type != ByteType && field.type != UndefinedType)
		return std::nullopt;

	constexpr uint16_t ThumbnailResource = 1036;
	constexpr qsizetype MaxResourceHeaderSize = 4 + 2 + 256 + 4, ThumbnailHeaderSize = 28;
	constexpr uint32_t JpegFormat = 1;

	// A resource: "8BIM", an ID, a Pascal string padded to an even size, the data's size, then the data padded to an even size.
	// Big-endian, whatever the TIFF's byte order.
	const int64_t end = field.valueOffset + field.count;
	int64_t position = field.valueOffset;
	for (int i = 0; i < MaxPhotoshopResources && position < end; ++i)
	{
		const QByteArray header = tiff.bytes(position, static_cast<qsizetype>(std::min<int64_t>(MaxResourceHeaderSize, end - position)));
		if (header.size() < 8 || !header.startsWith("8BIM"))
			return std::nullopt;

		const qsizetype nameSize = (static_cast<uchar>(header[6]) + 2) & ~qsizetype{ 1 };
		if (header.size() < 6 + nameSize + 4)
			return std::nullopt;

		const uint16_t id = qFromBigEndian<uint16_t>(header.data() + 4);
		const uint32_t size = qFromBigEndian<uint32_t>(header.data() + 6 + nameSize);
		const int64_t data = position + 6 + nameSize + 4;
		if (size > end - data)
			return std::nullopt;

		if (id == ThumbnailResource)
		{
			// The thumbnail's header: the format, the width, the height and three sizes, the last of them the JPEG's; then the JPEG
			const QByteArray thumbnail = tiff.bytes(data, ThumbnailHeaderSize);
			if (size <= ThumbnailHeaderSize || thumbnail.size() < ThumbnailHeaderSize)
				return std::nullopt;

			const auto read32 = [&](qsizetype offset) { return qFromBigEndian<uint32_t>(thumbnail.data() + offset); };
			const uint32_t width = read32(4), height = read32(8), jpegSize = read32(20);
			if (read32(0) != JpegFormat || width == 0 || height == 0 || width > MaxPreviewSide || height > MaxPreviewSide || jpegSize == 0)
				return std::nullopt;

			return TiffPreview{ .size = { static_cast<int>(width), static_cast<int>(height) }, .offset = data + ThumbnailHeaderSize,
				.length = std::min<int64_t>(jpegSize, size - ThumbnailHeaderSize) };
		}
		position = data + ((int64_t{ size } + 1) & ~int64_t{ 1 });
	}
	return std::nullopt;
}

} // namespace

FileRangeReader rangeReaderOf(QByteArrayView file)
{
	return [file](int64_t offset, qsizetype size) {
		return offset >= 0 && offset < file.size() && size > 0 ? file.sliced(offset, std::min<qsizetype>(size, file.size() - offset)).toByteArray() : QByteArray{};
	};
}

TiffPreviews findTiffPreviews(const FileRangeReader& read)
{
	const TiffFile tiff{ read };
	const std::optional<Ifd> ifd0 = tiff.ifdAt(tiff.firstIfd());
	if (!ifd0)
		return {};

	const std::optional<TiffFullSizeImage> behindPreview = findTiffImageBehindPreview(read);
	TiffPreviews previews{ .fullSize = behindPreview ? behindPreview->size : storedSize(tiff, *ifd0) };
	if (const std::optional<uint32_t> orientation = tiff.value(*ifd0, OrientationTag))
		previews.orientation = transformationsForExifOrientation(static_cast<uint16_t>(*orientation));
	else if (behindPreview)
		previews.orientation = behindPreview->orientation;
	const auto addPreview = [&](std::optional<TiffPreview> preview) {
		if (preview)
			previews.images.push_back(std::move(*preview));
	};

	if (behindPreview)
		addPreview(reducedResolutionPreview(tiff, *ifd0));

	if (const Field* subIfds = ifd0->field(SubIfdsTag))
	{
		for (const uint32_t offset : tiff.values(*subIfds, MaxSubIfds))
		{
			if (const std::optional<Ifd> ifd = tiff.ifdAt(offset))
				addPreview(reducedResolutionPreview(tiff, *ifd));
		}
	}

	// The chain ends, or goes on to the next page, at the first IFD that is not a smaller copy.
	// Not after a file's starting preview: the next smaller copy can be the next page's.
	int64_t offset = behindPreview ? 0 : ifd0->next;
	for (int i = 0; i < MaxChainedIfds && offset != 0; ++i)
	{
		const std::optional<Ifd> ifd = tiff.ifdAt(offset);
		if (!ifd || !isReducedResolution(tiff, *ifd))
			break;

		addPreview(reducedResolutionPreview(tiff, *ifd));
		offset = ifd->next;
	}

	if (const Field* photoshop = ifd0->field(PhotoshopTag))
		addPreview(photoshopThumbnail(tiff, *photoshop));
	return previews;
}

std::optional<TiffFullSizeImage> findTiffImageBehindPreview(const FileRangeReader& read)
{
	const TiffFile tiff{ read };
	const std::optional<Ifd> ifd0 = tiff.ifdAt(tiff.firstIfd());
	if (!ifd0 || !isReducedResolution(tiff, *ifd0))
		return std::nullopt;

	const auto orientation = [&](const Ifd& ifd) { return tiff.value(ifd, OrientationTag); };
	TiffFullSizeImage image{ .size = storedSize(tiff, *ifd0) }; // the preview, until a larger image is found
	const auto takeIfLarger = [&](uint32_t offset, const Ifd& ifd) {
		const QSize size = storedSize(tiff, ifd);
		if ((tiff.value(ifd, NewSubfileTypeTag).value_or(0) & TransparencyMask) != 0 || pixelCount(size) <= pixelCount(image.size))
			return;
		const uint32_t exifOrientation = orientation(ifd).value_or(orientation(*ifd0).value_or(1));
		image = { .ifdOffset = offset, .size = size, .orientation = transformationsForExifOrientation(static_cast<uint16_t>(exifOrientation)) };
	};

	if (const Field* subIfds = ifd0->field(SubIfdsTag))
	{
		for (const uint32_t offset : tiff.values(*subIfds, MaxSubIfds))
		{
			if (const std::optional<Ifd> ifd = tiff.ifdAt(offset); ifd && !isReducedResolution(tiff, *ifd))
				takeIfLarger(offset, *ifd);
		}
	}

	int64_t offset = ifd0->next;
	for (int i = 0; i < MaxChainedIfds && offset != 0 && image.ifdOffset == 0; ++i)
	{
		const std::optional<Ifd> ifd = tiff.ifdAt(offset);
		if (!ifd)
			break;
		if (!isReducedResolution(tiff, *ifd))
		{
			takeIfLarger(static_cast<uint32_t>(offset), *ifd);
			break;
		}
		offset = ifd->next;
	}
	return image.ifdOffset != 0 ? std::optional{ image } : std::nullopt;
}

QByteArray jpegWithTables(QByteArrayView jpegTables, QByteArray jpeg)
{
	if (!jpegTables.startsWith(Soi) || !jpeg.startsWith(Soi))
		return jpeg;

	QByteArrayView tables = jpegTables.sliced(Soi.size());
	if (tables.endsWith(Eoi))
		tables.chop(Eoi.size());
	jpeg.insert(Soi.size(), tables);
	return jpeg;
}

} // namespace ImageMetadata
