#include "TiffPreviews.h"
#include "MetadataTestData.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"

#include <QByteArray>
#include <QImageIOHandler>
#include <QSize>
RESTORE_COMPILER_WARNINGS

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <vector>

using namespace ImageMetadata;

namespace {

constexpr uint16_t NewSubfileTypeTag = 0x00FE, ImageWidthTag = 0x0100, BitsPerSampleTag = 0x0102, CompressionTag = 0x0103, PhotometricTag = 0x0106,
	StripOffsetsTag = 0x0111, SamplesPerPixelTag = 0x0115, StripByteCountsTag = 0x0117, PlanarConfigurationTag = 0x011C, SubIfdsTag = 0x014A,
	JpegTablesTag = 0x015B, PhotoshopTag = 0x8649;

const QSize PreviewSize{ 640, 480 };

[[nodiscard]] FileRangeReader readerOf(const QByteArray& file)
{
	return [file](int64_t offset, qsizetype size) { return offset >= 0 && offset < file.size() ? file.mid(offset, size) : QByteArray{}; };
}

[[nodiscard]] std::vector<TiffPreview> previewsOf(const QByteArray& file)
{
	return findTiffPreviews(readerOf(file)).images;
}

// entries with tag's entry replaced, or added
[[nodiscard]] std::vector<TestEntry> withEntry(std::vector<TestEntry> entries, const TestEntry& replacement)
{
	std::erase_if(entries, [&](const TestEntry& entry) { return entry.tag == replacement.tag; });
	entries.push_back(replacement);
	return entries;
}

[[nodiscard]] std::vector<TestEntry> withoutEntry(std::vector<TestEntry> entries, uint16_t tag)
{
	std::erase_if(entries, [&](const TestEntry& entry) { return entry.tag == tag; });
	return entries;
}

// IFD0 points to one SubIFD holding subIfdEntries
[[nodiscard]] QByteArray tiffWithSubIfd(ByteOrder order, const std::vector<TestEntry>& subIfdEntries)
{
	const uint32_t subIfd = 8 + ifdSize(1);
	return tiffHeader(order) + ifdAt(order, 8, { longEntry(SubIfdsTag, subIfd, order) }) + ifdAt(order, subIfd, subIfdEntries);
}

// A Photoshop image resource, with a name of nameSize characters
[[nodiscard]] QByteArray photoshopResource(uint16_t id, const QByteArray& data, int nameSize = 0)
{
	QByteArray name = static_cast<char>(nameSize) + QByteArray(nameSize, 'n');
	if (name.size() % 2 != 0)
		name += '\0';
	return "8BIM" + bytesOf(id, ByteOrder::Big) + name + bytesOf(static_cast<uint32_t>(data.size()), ByteOrder::Big) + data
		+ QByteArray(data.size() % 2, '\0');
}

// Resource 1036's data: its 28-byte header, then the JPEG
[[nodiscard]] QByteArray photoshopThumbnail(uint32_t format, QSize size, const QByteArray& jpeg)
{
	const auto be = [](uint32_t value) { return bytesOf(value, ByteOrder::Big); };
	return be(format) + be(static_cast<uint32_t>(size.width())) + be(static_cast<uint32_t>(size.height())) + be(static_cast<uint32_t>(size.width() * 3))
		+ be(static_cast<uint32_t>(size.width() * size.height() * 3)) + be(static_cast<uint32_t>(jpeg.size())) + bytesOf<uint16_t>(24, ByteOrder::Big)
		+ bytesOf<uint16_t>(1, ByteOrder::Big) + jpeg;
}

// IFD0 holds resources as its Photoshop image resources
[[nodiscard]] QByteArray tiffWithPhotoshopResources(ByteOrder order, const QByteArray& resources)
{
	return tiffHeader(order) + ifdAt(order, 8, { { PhotoshopTag, ByteType, static_cast<uint32_t>(resources.size()), resources } });
}

} // namespace

TEST_CASE("findTiffPreviews: reduced-resolution JPEG strips in a SubIFD and in the IFD chain", "[tiffpreviews]")
{
	const ByteOrder order = GENERATE(ByteOrder::Little, ByteOrder::Big);
	const QByteArray jpegTables = Soi + segment(0xDB, QByteArray(65, '\1')) + QByteArray{ "\xFF\xD9" };
	const QSize chainedSize{ 320, 240 };

	// IFD0, its SubIFD, a chained reduced-resolution IFD with JPEGTables, then the second page, which no preview comes from
	const auto subEntries = [&](uint32_t offset) { return jpegPreviewEntries(order, PreviewSize, offset, 1000); };
	const auto chainedEntries = [&](uint32_t offset) {
		return withEntry(jpegPreviewEntries(order, chainedSize, offset, 500), { JpegTablesTag, UndefinedType, static_cast<uint32_t>(jpegTables.size()), jpegTables });
	};
	const auto pageEntries = [&](uint32_t offset) { return withEntry(jpegPreviewEntries(order, PreviewSize, offset, 300), longEntry(NewSubfileTypeTag, 2, order)); };

	const uint32_t subIfd = 8 + ifdSize(2);
	const uint32_t chainedIfd = subIfd + static_cast<uint32_t>(ifdAt(order, 0, subEntries(0)).size());
	const uint32_t pageIfd = chainedIfd + static_cast<uint32_t>(ifdAt(order, 0, chainedEntries(0)).size());
	const uint32_t data = pageIfd + static_cast<uint32_t>(ifdAt(order, 0, pageEntries(0)).size());
	const QByteArray tiff = tiffHeader(order)
		+ ifdAt(order, 8, { shortEntry(OrientationTag, 6, order), longEntry(SubIfdsTag, subIfd, order) }, chainedIfd)
		+ ifdAt(order, subIfd, subEntries(data)) + ifdAt(order, chainedIfd, chainedEntries(data + 1000), pageIfd)
		+ ifdAt(order, pageIfd, pageEntries(data + 1500)) + QByteArray(1800, 'j');

	const TiffPreviews previews = findTiffPreviews(readerOf(tiff));
	CHECK(previews.orientation == QImageIOHandler::TransformationRotate90);
	REQUIRE(previews.images.size() == 2);
	CHECK(previews.images[0].size == PreviewSize);
	CHECK(previews.images[0].offset == data);
	CHECK(previews.images[0].length == 1000);
	CHECK(previews.images[0].bitmapSamples == 0);
	CHECK(previews.images[0].jpegTables.isEmpty());
	CHECK(previews.images[1].size == chainedSize);
	CHECK(previews.images[1].offset == data + 1000);
	CHECK(previews.images[1].length == 500);
	CHECK(previews.images[1].jpegTables == jpegTables);
	CHECK(previews.fullSize.isEmpty()); // IFD0 does not state it

	const std::vector<TestEntry> fullSizeImage = grayImageEntries(order, { 6000, 4000 }, 0, 0);
	const uint32_t previewIfd = 8 + ifdSize(fullSizeImage.size());
	const TiffPreviews ofFullSize = findTiffPreviews(readerOf(tiffHeader(order) + ifdAt(order, 8, fullSizeImage, previewIfd) + ifdAt(order, previewIfd, subEntries(0))));
	CHECK(ofFullSize.images.size() == 1);
	CHECK(ofFullSize.fullSize == QSize{ 6000, 4000 });
}

TEST_CASE("findTiffPreviews: a JPEG-compressed image is a preview only when reduced-resolution and in one 8-bit YCbCr or gray strip", "[tiffpreviews]")
{
	const ByteOrder order = GENERATE(ByteOrder::Little, ByteOrder::Big);
	const std::vector<TestEntry> valid = jpegPreviewEntries(order, PreviewSize, 4000, 1000);
	const auto shorts = [&](std::initializer_list<uint16_t> values) {
		QByteArray bytes;
		for (const uint16_t value : values)
			bytes += bytesOf(value, order);
		return bytes;
	};
	const auto previewCount = [&](const std::vector<TestEntry>& subIfdEntries) { return previewsOf(tiffWithSubIfd(order, subIfdEntries)).size(); };

	REQUIRE(previewCount(valid) == 1);
	// The older SubfileType marks a reduced-resolution image with 2
	CHECK(previewCount(withEntry(withoutEntry(valid, NewSubfileTypeTag), shortEntry(0x00FF, 2, order))) == 1);
	const std::vector<TestEntry> gray = withEntry(withEntry(withEntry(valid, shortEntry(SamplesPerPixelTag, 1, order)), shortEntry(PhotometricTag, 1, order)),
		shortEntry(BitsPerSampleTag, 8, order));
	CHECK(previewCount(gray) == 1);

	CHECK(previewCount(withoutEntry(valid, NewSubfileTypeTag)) == 0);
	CHECK(previewCount(withEntry(valid, longEntry(NewSubfileTypeTag, 5, order))) == 0); // a reduced-resolution transparency mask
	CHECK(previewCount(withEntry(valid, shortEntry(CompressionTag, 8, order))) == 0);   // deflate
	CHECK(previewCount(withEntry(valid, shortEntry(PhotometricTag, 2, order))) == 0);   // RGB
	CHECK(previewCount(withEntry(valid, shortEntry(PlanarConfigurationTag, 2, order))) == 0);
	CHECK(previewCount(withEntry(valid, { BitsPerSampleTag, ShortType, 3, shorts({ 16, 16, 16 }) })) == 0);
	CHECK(previewCount(withEntry(valid, { BitsPerSampleTag, ShortType, 1, shorts({ 8 }) })) == 0); // fewer than the samples
	CHECK(previewCount(withoutEntry(valid, BitsPerSampleTag)) == 0);
	CHECK(previewCount(withoutEntry(valid, ImageWidthTag)) == 0);
	CHECK(previewCount(withoutEntry(valid, StripOffsetsTag)) == 0);
	CHECK(previewCount(withEntry(valid, longEntry(StripByteCountsTag, 0, order))) == 0);
	// Two strips are two JPEGs
	const QByteArray twoLongs = bytesOf<uint32_t>(4000, order) + bytesOf<uint32_t>(4500, order);
	CHECK(previewCount(withEntry(withEntry(valid, { StripOffsetsTag, LongType, 2, twoLongs }), { StripByteCountsTag, LongType, 2, twoLongs })) == 0);
}

TEST_CASE("findTiffPreviews: a reduced-resolution image in one uncompressed 8-bit RGB or gray strip is a preview", "[tiffpreviews]")
{
	const ByteOrder order = GENERATE(ByteOrder::Little, ByteOrder::Big);
	const QSize size{ 160, 107 };
	const auto bitmapEntries = [&](uint16_t photometric, uint32_t length) {
		return withEntry(withEntry(jpegPreviewEntries(order, size, 4000, length), shortEntry(CompressionTag, 1, order)), shortEntry(PhotometricTag, photometric, order));
	};
	const auto previewsIn = [&](const std::vector<TestEntry>& subIfdEntries) { return previewsOf(tiffWithSubIfd(order, subIfdEntries)); };

	// The strip may be longer than the bitmap
	for (const uint32_t length : { 160u * 107 * 3, 160u * 107 * 3 + 5 })
	{
		const std::vector<TiffPreview> rgb = previewsIn(bitmapEntries(2, length));
		REQUIRE(rgb.size() == 1);
		CHECK(rgb[0].size == size);
		CHECK(rgb[0].offset == 4000);
		CHECK(rgb[0].length == 160 * 107 * 3);
		CHECK(rgb[0].bitmapSamples == 3);
	}

	const std::vector<TiffPreview> gray = previewsIn(withEntry(withEntry(bitmapEntries(1, 160 * 107), shortEntry(SamplesPerPixelTag, 1, order)),
		shortEntry(BitsPerSampleTag, 8, order)));
	REQUIRE(gray.size() == 1);
	CHECK(gray[0].length == 160 * 107);
	CHECK(gray[0].bitmapSamples == 1);

	CHECK(previewsIn(bitmapEntries(2, 160 * 107 * 3 - 1)).empty());
	CHECK(previewsIn(bitmapEntries(6, 160 * 107 * 3)).empty()); // YCbCr
	CHECK(previewsIn(withEntry(bitmapEntries(2, 160 * 107 * 3), shortEntry(PlanarConfigurationTag, 2, order))).empty());
	CHECK(previewsIn(withEntry(bitmapEntries(2, 160 * 107 * 3), shortEntry(CompressionTag, 5, order))).empty()); // LZW
}

TEST_CASE("findTiffPreviews: the thumbnail of the Photoshop image resources", "[tiffpreviews]")
{
	const ByteOrder order = GENERATE(ByteOrder::Little, ByteOrder::Big);
	const QByteArray jpeg = jpegFile({});
	const QSize size{ 256, 171 };
	// An odd-sized resource with a name precedes the thumbnail: both are padded to an even size
	const QByteArray before = photoshopResource(1005, QByteArray(15, 'r'), 4);
	const QByteArray tiff = tiffWithPhotoshopResources(order, before + photoshopResource(1036, photoshopThumbnail(1, size, jpeg)));

	const std::vector<TiffPreview> previews = previewsOf(tiff);
	REQUIRE(previews.size() == 1);
	CHECK(previews[0].size == size);
	CHECK(previews[0].length == jpeg.size());
	CHECK(previews[0].jpegTables.isEmpty());
	REQUIRE(previews[0].offset + previews[0].length <= tiff.size());
	CHECK(tiff.mid(previews[0].offset, previews[0].length) == jpeg);

	// Format 0 is raw RGB; resource 1033 holds Photoshop 4's thumbnail, in BGR order
	CHECK(previewsOf(tiffWithPhotoshopResources(order, photoshopResource(1036, photoshopThumbnail(0, size, jpeg)))).empty());
	CHECK(previewsOf(tiffWithPhotoshopResources(order, photoshopResource(1033, photoshopThumbnail(1, size, jpeg)))).empty());
	CHECK(previewsOf(tiffWithPhotoshopResources(order, before)).empty());
	CHECK(previewsOf(tiffWithPhotoshopResources(order, QByteArray(40, 'x'))).empty());
	// The resource's stated size reaches past the field
	const QByteArray thumbnail = photoshopResource(1036, photoshopThumbnail(1, size, jpeg));
	CHECK(previewsOf(tiffWithPhotoshopResources(order, thumbnail.first(thumbnail.size() - 4))).empty());
}

TEST_CASE("findTiffPreviews: files without a readable TIFF structure have no previews", "[tiffpreviews]")
{
	const ByteOrder order = GENERATE(ByteOrder::Little, ByteOrder::Big);
	const QByteArray tiff = tiffWithSubIfd(order, jpegPreviewEntries(order, PreviewSize, 4000, 1000));
	REQUIRE(previewsOf(tiff).size() == 1);

	CHECK(previewsOf({}).empty());
	CHECK(previewsOf(jpegFile({})).empty());
	CHECK(previewsOf(tiff.first(7)).empty());
	// BigTIFF's version is 43
	CHECK(previewsOf(tiff.first(2) + bytesOf<uint16_t>(43, order) + tiff.sliced(4)).empty());
	// IFD0 lies past the end of the file; the SubIFD's BitsPerSample values are cut short
	CHECK(previewsOf(tiff.first(4) + bytesOf<uint32_t>(100000, order) + tiff.sliced(8)).empty());
	CHECK(previewsOf(tiff.first(tiff.size() - 3)).empty());

	// A chain of reduced-resolution IFDs that loops back to itself ends
	const uint32_t loopedIfd = 8 + ifdSize(0);
	const QByteArray looped = tiffHeader(order) + ifdAt(order, 8, {}, loopedIfd)
		+ ifdAt(order, loopedIfd, jpegPreviewEntries(order, PreviewSize, 4000, 1000), loopedIfd);
	const size_t loopedCount = previewsOf(looped).size();
	CHECK(loopedCount >= 1);
	CHECK(loopedCount <= 64);
}

TEST_CASE("jpegWithTables: a TIFF's JPEGTables go after the strip's SOI", "[tiffpreviews]")
{
	const QByteArray quantization = segment(0xDB, QByteArray(65, '\1')), huffman = segment(0xC4, QByteArray(20, '\2'));
	const QByteArray strip = jpegFile(segment(0xC0, QByteArray(15, '\3')));
	const QByteArray whole = Soi + quantization + huffman + strip.sliced(2);

	CHECK(jpegWithTables(Soi + quantization + huffman + QByteArray{ "\xFF\xD9" }, strip) == whole);
	// The EOI may be missing
	CHECK(jpegWithTables(Soi + quantization + huffman, strip) == whole);
	CHECK(jpegWithTables({}, strip) == strip);
	CHECK(jpegWithTables(quantization, strip) == strip);
	CHECK(jpegWithTables(Soi + quantization, strip.sliced(2)) == strip.sliced(2));
}

TEST_CASE("findTiffImageBehindPreview: the full-size image of a file that starts with its thumbnail", "[tiffpreviews]")
{
	const ByteOrder order = GENERATE(ByteOrder::Little, ByteOrder::Big);
	const FullSizeIfd placement = GENERATE(FullSizeIfd::SubIfd, FullSizeIfd::Chained);
	const auto find = [&](const std::vector<TestEntry>& ifd0Extra, const std::vector<TestEntry>& fullSizeExtra) {
		return findTiffImageBehindPreview(readerOf(tiffWithThumbnailFirst(order, placement, ifd0Extra, fullSizeExtra)));
	};

	const std::optional<TiffFullSizeImage> image = find({}, {});
	REQUIRE(image);
	CHECK(image->ifdOffset == 8 + ifdSize(placement == FullSizeIfd::SubIfd ? 10 : 9));
	CHECK(image->size == QSize{ 64, 32 });
	CHECK(image->orientation == QImageIOHandler::TransformationNone);
	CHECK(image->uprightSize() == QSize{ 64, 32 });

	// IFD0's orientation applies unless the image states its own
	const std::optional<TiffFullSizeImage> turned = find({ shortEntry(OrientationTag, 6, order) }, {});
	REQUIRE(turned);
	CHECK(turned->orientation == QImageIOHandler::TransformationRotate90);
	CHECK(turned->uprightSize() == QSize{ 32, 64 });
	const std::optional<TiffFullSizeImage> ownOrientation = find({ shortEntry(OrientationTag, 6, order) }, { shortEntry(OrientationTag, 1, order) });
	REQUIRE(ownOrientation);
	CHECK(ownOrientation->orientation == QImageIOHandler::TransformationNone);
}

TEST_CASE("findTiffImageBehindPreview: empty unless IFD0 is a thumbnail of a larger image", "[tiffpreviews]")
{
	constexpr ByteOrder order = ByteOrder::Little;
	// IFD0 holds an image of firstSize; the IFD chained after it, one of nextSize
	const auto finds = [&](QSize firstSize, uint32_t firstSubfileType, QSize nextSize, uint32_t nextSubfileType) {
		const std::vector<TestEntry> first = grayImageEntries(order, firstSize, 0, firstSubfileType);
		const uint32_t next = 8 + ifdSize(first.size());
		const QByteArray tiff = tiffHeader(order) + ifdAt(order, 8, first, next) + ifdAt(order, next, grayImageEntries(order, nextSize, 0, nextSubfileType));
		return findTiffImageBehindPreview(readerOf(tiff)).has_value();
	};
	const QSize small{ 60, 40 }, large{ 600, 400 };

	CHECK(finds(small, 1, large, 0));
	CHECK(finds(small, 1, large, 2)); // a page of a multi-page file
	CHECK_FALSE(finds(small, 0, large, 0)); // two pages
	CHECK_FALSE(finds(large, 0, small, 1)); // the usual order
	CHECK_FALSE(finds(large, 1, large, 0)); // no more pixels: page 1 marked wrongly
	CHECK_FALSE(finds(small, 1, large, 1)); // another thumbnail
	CHECK_FALSE(finds(small, 1, large, 4)); // a transparency mask
	CHECK_FALSE(findTiffImageBehindPreview(readerOf("not a TIFF")));

	// The larger of two SubIFDs
	const std::vector<TestEntry> thumbnail = withEntry(grayImageEntries(order, small, 0, 1), { SubIfdsTag, LongType, 2, QByteArray(8, '\0') });
	const uint32_t firstSubIfd = 8 + ifdSize(thumbnail.size()) + 8, secondSubIfd = firstSubIfd + ifdSize(9);
	const QByteArray tiff = tiffHeader(order)
		+ ifdAt(order, 8, withEntry(thumbnail, { SubIfdsTag, LongType, 2, bytesOf(firstSubIfd, order) + bytesOf(secondSubIfd, order) }))
		+ ifdAt(order, firstSubIfd, grayImageEntries(order, { 300, 200 }, 0, 0)) + ifdAt(order, secondSubIfd, grayImageEntries(order, large, 0, 0));
	const std::optional<TiffFullSizeImage> image = findTiffImageBehindPreview(readerOf(tiff));
	REQUIRE(image);
	CHECK(image->ifdOffset == secondSubIfd);
}

TEST_CASE("findTiffPreviews: a file that starts with its thumbnail offers that and no other page's", "[tiffpreviews]")
{
	const ByteOrder order = GENERATE(ByteOrder::Little, ByteOrder::Big);
	const FullSizeIfd placement = GENERATE(FullSizeIfd::SubIfd, FullSizeIfd::Chained);
	const TiffPreviews previews = findTiffPreviews(readerOf(tiffWithThumbnailFirst(order, placement, {}, { shortEntry(OrientationTag, 6, order) })));
	REQUIRE(previews.images.size() == 1);
	CHECK(previews.images[0].size == QSize{ 8, 4 });
	CHECK(previews.images[0].bitmapSamples == 1);
	CHECK(previews.fullSize == QSize{ 64, 32 });
	CHECK(previews.orientation == QImageIOHandler::TransformationRotate90); // only the full-size image states it

	// Two pages, each a thumbnail in the IFD chain with its full-size image in a SubIFD
	const uint32_t secondThumbnail = 8 + ifdSize(10), firstPage = secondThumbnail + ifdSize(10), secondPage = firstPage + ifdSize(9);
	const auto thumbnailIfd = [&](uint32_t offset, QSize size, uint32_t page, uint32_t next) {
		return ifdAt(order, offset, withEntry(grayImageEntries(order, size, 0, 1), longEntry(SubIfdsTag, page, order)), next);
	};
	const QByteArray twoPages = tiffHeader(order) + thumbnailIfd(8, { 60, 40 }, firstPage, secondThumbnail) + thumbnailIfd(secondThumbnail, { 61, 41 }, secondPage, 0)
		+ ifdAt(order, firstPage, grayImageEntries(order, { 600, 400 }, 0, 2)) + ifdAt(order, secondPage, grayImageEntries(order, { 610, 410 }, 0, 2));
	const std::vector<TiffPreview> firstPagePreviews = previewsOf(twoPages);
	REQUIRE(firstPagePreviews.size() == 1);
	CHECK(firstPagePreviews[0].size == QSize{ 60, 40 });
}
