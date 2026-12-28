#include "Xmp.h"
#include "PngStructure.h"

DISABLE_COMPILER_WARNINGS
#include <QLatin1StringView>
#include <QStringView>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <array>
#include <span>
#include <utility>

namespace ImageMetadata {

namespace {

using Name = QLatin1StringView;

constexpr Name RdfNamespace{ "http://www.w3.org/1999/02/22-rdf-syntax-ns#" };
constexpr Name XmpMetaNamespace{ "adobe:ns:meta/" };

constexpr std::array DublinCoreFields{ Name{ "contributor" }, Name{ "coverage" }, Name{ "creator" }, Name{ "date" }, Name{ "description" },
	Name{ "language" }, Name{ "publisher" }, Name{ "rights" }, Name{ "subject" }, Name{ "title" } };
constexpr std::array BasicFields{ Name{ "Label" }, Name{ "Rating" } };
constexpr std::array RightsFields{ Name{ "Certificate" }, Name{ "Marked" }, Name{ "Owner" }, Name{ "UsageTerms" }, Name{ "WebStatement" } };
constexpr std::array PhotoshopFields{ Name{ "AuthorsPosition" }, Name{ "CaptionWriter" }, Name{ "Category" }, Name{ "City" }, Name{ "Country" },
	Name{ "Credit" }, Name{ "DateCreated" }, Name{ "Headline" }, Name{ "Instructions" }, Name{ "Source" }, Name{ "State" },
	Name{ "SupplementalCategories" }, Name{ "TransmissionReference" }, Name{ "Urgency" } };
constexpr std::array LightroomFields{ Name{ "hierarchicalSubject" } };
constexpr std::array IptcCoreFields{ Name{ "AltTextAccessibility" }, Name{ "CountryCode" }, Name{ "CreatorContactInfo" },
	Name{ "ExtDescrAccessibility" }, Name{ "IntellectualGenre" }, Name{ "Location" }, Name{ "Scene" }, Name{ "SubjectCode" } };
constexpr std::array IptcExtensionFields{ Name{ "ArtworkOrObject" }, Name{ "DigitalSourceType" }, Name{ "Event" }, Name{ "LocationCreated" },
	Name{ "LocationShown" }, Name{ "OrganisationInImageCode" }, Name{ "OrganisationInImageName" }, Name{ "PersonInImage" },
	Name{ "PersonInImageWDetails" } };
constexpr std::array PlusFields{ Name{ "CopyrightOwner" }, Name{ "ImageCreator" }, Name{ "Licensor" } };

struct Schema
{
	Name uri;
	Name prefix; // the conventional one: some readers look for it instead of the namespace
	std::span<const Name> descriptiveFields;
};

constexpr std::array Schemas{
	Schema{ Name{ "http://purl.org/dc/elements/1.1/" }, Name{ "dc" }, DublinCoreFields },
	Schema{ Name{ "http://ns.adobe.com/xap/1.0/" }, Name{ "xmp" }, BasicFields },
	Schema{ Name{ "http://ns.adobe.com/xap/1.0/rights/" }, Name{ "xmpRights" }, RightsFields },
	Schema{ Name{ "http://ns.adobe.com/photoshop/1.0/" }, Name{ "photoshop" }, PhotoshopFields },
	Schema{ Name{ "http://ns.adobe.com/lightroom/1.0/" }, Name{ "lr" }, LightroomFields },
	Schema{ Name{ "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/" }, Name{ "Iptc4xmpCore" }, IptcCoreFields },
	Schema{ Name{ "http://iptc.org/std/Iptc4xmpExt/2008-02-29/" }, Name{ "Iptc4xmpExt" }, IptcExtensionFields },
	Schema{ Name{ "http://ns.useplus.org/ldf/xmp/1.0/" }, Name{ "plus" }, PlusFields },
};

bool isDescriptive(QStringView namespaceUri, QStringView field)
{
	const auto schema = std::ranges::find_if(Schemas, [&](const Schema& listed) { return namespaceUri == listed.uri; });
	return schema != Schemas.end() && std::ranges::any_of(schema->descriptiveFields, [&](Name listed) { return field == listed; });
}

// Copies the element reader is at the start of, with its content; leaves reader at its end, or at an error
void copyElement(QXmlStreamReader& reader, QXmlStreamWriter& writer)
{
	int depth = 0;
	do
	{
		if (reader.isStartElement())
		{
			++depth;
			writer.writeStartElement(reader.namespaceUri(), reader.name());
			const QXmlStreamAttributes attributes = reader.attributes();
			for (const QXmlStreamAttribute& attribute : attributes)
			{
				if (attribute.namespaceUri().isEmpty())
					writer.writeAttribute(attribute.name(), attribute.value());
				else
					writer.writeAttribute(attribute.namespaceUri(), attribute.name(), attribute.value());
			}
		}
		else if (reader.isEndElement())
		{
			--depth;
			writer.writeEndElement();
		}
		else if (reader.isCharacters())
			writer.writeCharacters(reader.text());
	} while (depth > 0 && reader.readNext() != QXmlStreamReader::Invalid);
}

} // namespace

QByteArray descriptiveXmp(const QByteArray& packet)
{
	if (packet.size() > MaxXmpSize)
		return {};

	QXmlStreamReader reader{ packet };
	const auto isRdf = [&reader](QStringView name) { return reader.namespaceUri() == RdfNamespace && reader.name() == name; };
	while (!reader.atEnd() && !(reader.isStartElement() && isRdf(u"RDF")))
		reader.readNext();

	QByteArray result;
	QXmlStreamWriter writer{ &result };
	writer.writeProcessingInstruction(QStringLiteral("xpacket"), QStringLiteral("begin=\"\uFEFF\" id=\"W5M0MpCehiHzreSzNTczkc9d\""));
	writer.writeNamespace(XmpMetaNamespace, "x");
	writer.writeStartElement(XmpMetaNamespace, "xmpmeta");
	writer.writeNamespace(RdfNamespace, "rdf");
	writer.writeStartElement(RdfNamespace, "RDF");
	for (const Schema& schema : Schemas)
		writer.writeNamespace(schema.uri, schema.prefix);
	writer.writeStartElement(RdfNamespace, "Description");
	writer.writeAttribute(RdfNamespace, "about", "");

	// A field is an attribute or a child element of a Description; a packet may spread them over several Descriptions
	bool hasFields = false;
	while (reader.readNextStartElement())
	{
		if (!isRdf(u"Description"))
		{
			reader.skipCurrentElement();
			continue;
		}
		const QXmlStreamAttributes attributes = reader.attributes();
		for (const QXmlStreamAttribute& attribute : attributes)
		{
			if (!isDescriptive(attribute.namespaceUri(), attribute.name()))
				continue;
			writer.writeTextElement(attribute.namespaceUri(), attribute.name(), attribute.value());
			hasFields = true;
		}
		while (reader.readNextStartElement())
		{
			if (isDescriptive(reader.namespaceUri(), reader.name()))
			{
				copyElement(reader, writer);
				hasFields = true;
			}
			else
				reader.skipCurrentElement();
		}
	}
	if (!hasFields || reader.hasError())
		return {};

	for (int element = 0; element < 3; ++element) // Description, RDF, xmpmeta
		writer.writeEndElement();
	writer.writeProcessingInstruction(QStringLiteral("xpacket"), QStringLiteral("end=\"r\""));
	return result;
}

QByteArray jpegWithXmp(QByteArrayView jpeg, QByteArrayView packet)
{
	if (packet.empty() || packet.size() > MaxJpegXmpSize)
		return jpeg.toByteArray();

	QByteArray payload;
	payload.reserve(JpegXmpHeader.size() + packet.size());
	payload += JpegXmpHeader;
	payload += packet;
	return jpegWithApp1(jpeg, payload);
}

QByteArray pngWithXmp(QByteArray png, QByteArrayView packet)
{
	if (packet.empty())
		return png;

	// The keyword, NUL, the compression flag and method, then the empty language tag and translated keyword, each ended by NUL
	QByteArray data;
	data.reserve(PngXmpKeyword.size() + 5 + packet.size());
	data += PngXmpKeyword;
	data += QByteArray(5, '\0');
	data += packet;
	return pngWithChunk(std::move(png), "iTXt", data);
}

} // namespace ImageMetadata
