#include "EmbeddedMetadata.h"
#include "MetadataTestData.h"
#include "Xmp.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"

#include <QByteArray>
#include <QXmlStreamReader>
RESTORE_COMPILER_WARNINGS

using namespace ImageMetadata;

namespace {

// A packet with one Description, with attributes and content; the prefixes are the conventional ones, except k for Dublin Core
[[nodiscard]] QByteArray packetWith(const QByteArray& attributes, const QByteArray& content)
{
	return "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
		"<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" xmlns:k=\"http://purl.org/dc/elements/1.1/\""
		" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmlns:tiff=\"http://ns.adobe.com/tiff/1.0/\" xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\""
		" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" " + attributes + ">" + content
		+ "</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>";
}

[[nodiscard]] bool isWellFormed(const QByteArray& xml)
{
	QXmlStreamReader reader{ xml };
	while (!reader.atEnd())
		reader.readNext();
	return !reader.hasError();
}

const QByteArray Keywords = "<k:subject><rdf:Bag><rdf:li>lake</rdf:li><rdf:li>M\xC3\xBCnchen &amp; more</rdf:li></rdf:Bag></k:subject>";

} // namespace

TEST_CASE("descriptiveXmp: keeps the descriptive fields under the conventional prefixes and nothing else", "[xmp]")
{
	const QByteArray source = packetWith("xmp:Rating=\"4\" xmp:CreatorTool=\"Editor\" tiff:Orientation=\"6\" crs:HasSettings=\"True\" hdrgm:Version=\"1.0\"",
		Keywords + "<k:format>image/tiff</k:format><k:title><rdf:Alt><rdf:li xml:lang=\"x-default\">A &lt;lake&gt;</rdf:li></rdf:Alt></k:title>"
		"<crs:ToneCurve><rdf:Seq><rdf:li>0, 0</rdf:li></rdf:Seq></crs:ToneCurve>");
	const QByteArray result = descriptiveXmp(source);
	CAPTURE(result.toStdString());
	CHECK(isWellFormed(result));
	CHECK(result.startsWith("<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"));
	CHECK(result.endsWith("<?xpacket end=\"r\"?>"));
	CHECK(result.contains("<xmp:Rating>4</xmp:Rating>"));
	CHECK(result.contains("<dc:subject><rdf:Bag><rdf:li>lake</rdf:li><rdf:li>M\xC3\xBCnchen &amp; more</rdf:li></rdf:Bag></dc:subject>"));
	CHECK(result.contains("<rdf:li xml:lang=\"x-default\">A &lt;lake&gt;</rdf:li>"));
	for (const char* left : { "CreatorTool", "Orientation", "HasSettings", "hdrgm", "format", "ToneCurve", "0, 0" })
	{
		CAPTURE(left);
		CHECK_FALSE(result.contains(left));
	}
	CHECK(descriptiveXmp(result) == result);
}

TEST_CASE("descriptiveXmp: empty without a descriptive field; for damaged XML; without RDF", "[xmp]")
{
	const QByteArray whole = packetWith("", Keywords);
	REQUIRE_FALSE(descriptiveXmp(whole).isEmpty());
	CHECK_FALSE(descriptiveXmp(whole + QByteArray(3, '\0')).isEmpty()); // a TIFF's or a raw's packet may be padded

	CHECK(descriptiveXmp({}).isEmpty());
	CHECK(descriptiveXmp("not XML").isEmpty());
	CHECK(descriptiveXmp("<a><b/></a>").isEmpty());
	CHECK(descriptiveXmp(packetWith("tiff:Orientation=\"6\"", "")).isEmpty());
	CHECK(descriptiveXmp(whole.first(whole.indexOf("</k:subject>"))).isEmpty());
	CHECK(descriptiveXmp(packetWith("", Keywords + "<xmp:Label>&undefined;</xmp:Label>")).isEmpty());
}

TEST_CASE("descriptiveXmp: reads a packet of MaxXmpSize; none longer", "[xmp]")
{
	const QByteArray packet = packetWith("", Keywords);
	const QByteArray longest = packet + QByteArray(MaxXmpSize - packet.size(), ' ');
	CHECK(descriptiveXmp(longest) == descriptiveXmp(packet));
	CHECK(descriptiveXmp(longest + ' ').isEmpty());
}

TEST_CASE("readEmbeddedMetadata: the XMP of a JPEG; a PNG; a TIFF; a WebP", "[xmp]")
{
	const QByteArray packet = packetWith("", Keywords);
	const QByteArray pngStart = QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(13, '\0'));
	const QByteArray png = pngStart + pngChunk("IEND", {});
	const QByteArray compressed = qCompress(packet).sliced(4); // without qCompress()'s size prefix

	CHECK(readEmbeddedMetadata(jpegWithXmp(jpegFile(exifSegment(exifTiff(ByteOrder::Little, { { OrientationTag, 6 } }))), packet)).xmp == packet);
	CHECK(readEmbeddedMetadata(jpegFile({})).xmp.isEmpty());

	CHECK(readEmbeddedMetadata(pngWithXmp(png, packet)).xmp == packet);
	const auto withText = [&](const char* type, const QByteArray& afterKeyword) {
		return readEmbeddedMetadata(pngStart + pngChunk(type, "XML:com.adobe.xmp" + afterKeyword) + pngChunk("IEND", {})).xmp;
	};
	CHECK(withText("tEXt", QByteArray(1, '\0') + packet) == packet);
	CHECK(withText("zTXt", QByteArray(2, '\0') + compressed) == packet);
	CHECK(withText("iTXt", QByteArray{ "\0\1\0en\0k\0", 8 } + compressed) == packet);
	CHECK(withText("iTXt", QByteArray{ "\0\0\0en", 5 }).isEmpty()); // cut short
	CHECK(withText("tEXt", "2" + QByteArray(1, '\0') + packet).isEmpty()); // another keyword
	CHECK(readEmbeddedMetadata(png).xmp.isEmpty());

	const TestEntry xmpEntry{ 0x02BC, ByteType, static_cast<uint32_t>(packet.size()), packet };
	CHECK(readEmbeddedMetadata(tiffWithIfds(ByteOrder::Big, { xmpEntry })).xmp == packet);
	// IFD0 describes the thumbnail, but its XMP is the file's
	CHECK(readEmbeddedMetadata(tiffWithThumbnailFirst(ByteOrder::Little, FullSizeIfd::SubIfd, { xmpEntry })).xmp == packet);

	const auto riffChunk = [](const char* type, const QByteArray& data) {
		return type + bytesOf(static_cast<uint32_t>(data.size()), ByteOrder::Little) + data + QByteArray(data.size() % 2, '\0');
	};
	const QByteArray chunks = "WEBP" + riffChunk("VP8 ", "image") + riffChunk("XMP ", packet);
	CHECK(readEmbeddedMetadata(riffChunk("RIFF", chunks)).xmp == packet);
}

TEST_CASE("jpegWithXmp and pngWithXmp: nothing for an empty packet; a packet too long for a JPEG's segment goes into a PNG", "[xmp]")
{
	const QByteArray jpeg = jpegFile({}), png = QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(13, '\0')) + pngChunk("IEND", {});
	CHECK(jpegWithXmp(jpeg, {}) == jpeg);
	CHECK(pngWithXmp(png, {}) == png);

	const QByteArray fitting(MaxJpegXmpSize, 'x'), tooLong(MaxJpegXmpSize + 1, 'x');
	CHECK(readEmbeddedMetadata(jpegWithXmp(jpeg, fitting)).xmp == fitting);
	CHECK(jpegWithXmp(jpeg, tooLong) == jpeg);
	CHECK(readEmbeddedMetadata(pngWithXmp(png, tooLong)).xmp == tooLong);
}
